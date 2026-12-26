"""Compile and inspect the private NVKMD Metal link. Never launch a built artifact."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shlex
import subprocess
import struct

os.umask(0o077)
root = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser(description=__doc__)
for arg in ("m1", "out"):
    parser.add_argument(arg, type=lambda s: Path(s).resolve())
parser.add_argument("--frontend-only", action="store_true", help="compile just 01 objects without linking")
args = parser.parse_args()
out = args.out
out.mkdir(mode=0o700)
log = (out / "build.log").open("x")
env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", LC_ALL="C", HOME=str(out), TMPDIR=str(out),
           CLANG_MODULE_CACHE_PATH=str(out / "modules"), ZERO_AR_DATE="1")
deps = args.m1 / "deps"
mesa = deps / "mesa"
nak = mesa / "build/src/nouveau/compiler/libnak_rs.a"
sdk = deps / "ogkm/src/common/sdk/nvidia/inc"
sources = {
    "entry": "plugin/NVMTLNativeEntry.m", "compiler": "native/air/NVAirCompilerClient.m",
    "policy": "native/m2a/nvkmd/policy.c", "compute": "native/m2a/nvkmd/compute.c",
    "receipt": "native/m2a/rm/receipt/import.c", "shader": "native/m2a/shader/import.c",
    **{s: "native/commands/" + s + ".c" for s in ("compute_batch","compute_qmd","ga102_push","bindings")}
}
inputs = {}

def check(ok, why):
    if not ok:
        raise RuntimeError(why)

def run(*args):
    cmd = list(map(str, args))
    print("+", shlex.join(cmd), file=log, flush=True)
    proc = subprocess.run(cmd, shell=False, cwd=root, env=env, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(proc.stdout, file=log, flush=True)
    check(not proc.returncode, str(cmd[0]) + "\n" + proc.stdout[-2400:])
    return proc.stdout

def pin(path, digest=None):
    path = path.resolve()
    actual = hashlib.sha256(path.read_bytes()).hexdigest()
    check(digest is None or actual == digest, "unsealed input " + str(path))
    check(inputs.setdefault(str(path),actual) == actual, "input changed " + str(path))

def embed(path, name, data):
    path.write_text("static const unsigned char " + name + "[] = {\n" +
                    ",\n".join(", ".join(map(str,data[i:i+24])) for i in range(0,len(data),24)) + "\n};\n")

pin(Path(__file__))
pin(nak,"1e2588ad6590cf1293168d714b70bfaf7dccc27ab88a553af083b40400a4ba25")
receipt = plistlib.dumps({"ok": False}, fmt=plistlib.FMT_BINARY, sort_keys=True)
p = {"submit": False}
profile = plistlib.dumps(p, fmt=plistlib.FMT_BINARY, sort_keys=True)
(out / "disabled.plist").write_bytes(profile)
embed(out / "nvmtl_managed_profile.h","nm3_profile",profile)
embed(out / "nvmtl_m2a_reference.h","nvmtl_m2a_reference",receipt)
for tool in ("clang","ld","nm","otool","ar"):
    pin(Path(run("/usr/bin/xcrun","--find",tool).strip()))
run("/usr/bin/clang","--version")
for opt in ("--show-sdk-version", "--show-sdk-build-version"):
    run("/usr/bin/xcrun","--sdk","macosx",opt)
arch = ["-arch","x86_64","-mmacosx-version-min=15.0"]
common = arch + ["-O2","-fvisibility=hidden","-fno-lto","-fno-modules","-Werror","-I",out]
objc = ["-fobjc-arc","-Wno-protocol","-Wno-incomplete-implementation","-Wno-objc-protocol-property-synthesis",
        "-DNVMTL_M2_NATIVE_ONLY=1","-DNVMTL_M2_WITH_SESSION=1","-DNVMTL_M2_MANAGED=1"]
cflags = ["-Wall","-Wextra","-Wpedantic","-std=c11","-DHAVE_STRUCT_TIMESPEC","-DHAVE_PTHREAD",
          "-DHAVE_FUNC_ATTRIBUTE_PACKED","-DHAVE___BUILTIN_EXPECT","-DHAVE___BUILTIN_UNREACHABLE",
          "-isystem",sdk]
for directory in ("src","src/compiler/nir","build/src/compiler/nir","build/src","include",
                  "src/nouveau/compiler","src/nouveau/headers","src/nouveau/headers/nvidia/classes"):
    cflags.extend(["-isystem",mesa / directory])
objects = {}
for key,src in sources.items():
    options = objc if src.endswith(".m") else cflags
    path = out / (key + ".o")
    dep = out / (key + ".d")
    run("/usr/bin/clang", *common, *options, "-MD","-MF",dep,"-MT",key,"-c",src,"-o",path)
    for f in shlex.split(dep.read_text().replace("\\\n"," ").split(":",1)[1]):
        file = (root / f).resolve()
        if not str(file).startswith("/Applications/Xcode.app/"):
            pin(file)
    objects[key] = path
for key, symbols in {
    "entry":{"_nm3_compute","_nm3_policy","_OBJC_CLASS_$_NVAirCompilerClient"},
    "compute":{"_nm3_policy","_nm3_open","_nm3_prepare_image","_nm3_exec_sync","_nm3_freeze_and_close",
               "_nm2a_rm_import","_nvmtl_record_fixture_compute","_nvmtl_encode_compute_readback"},
    "compute_qmd":{"_nak_fill_qmd","_nak_qmd_size_B"}
}.items():
    imports = set(run("/usr/bin/nm","-uj",objects[key]).splitlines())
    check(symbols <= imports, "missing edges " + key + str(symbols - imports))
(out / "inputs.json").write_text(json.dumps(inputs,sort_keys=True,indent=2)+"\n")
if args.frontend_only:
    print("01 objects only. No provider, link, load or execution.")
    raise SystemExit(0)

# Provider directories are imported from reviewed commit archives by 01, never from a live peer.
for kind, functions in {
    "image": {"_nm3_prepare_image"},
    "owner": {"_nm3_open", "_nm3_exec_sync", "_nm3_freeze_and_close"}
}.items():
    directory = root/"native/m2a/nvkmd"/kind
    builder = (directory if kind == "image" else Path(__file__).parent/"owner")/"build.sh"
    check(builder.is_file() and not builder.is_symlink(), "provider missing: " + kind)
    pin(builder)
    for f in directory.rglob("*"):
        check(not f.is_symlink(), "symlink in provider")
        if f.is_file():
            pin(f)
    sub = out/kind
    sub.mkdir(mode=0o700)
    run("/bin/sh", builder, sub, args.m1)
    obj = sub/(kind+".o")
    check(obj.is_file() and not obj.is_symlink(), "provider output " + kind)
    pin(obj)
    defined = set(run("/usr/bin/nm","-jU",obj).splitlines())
    check(functions <= defined, "provider definitions " + str(functions-defined))
    objects[kind] = obj

# A strict two-level link. Neither unresolved private names nor a dynamic lookup fallback are allowed.
bundle = out/"NativeMetalManaged"
linkmap = out/"managed.map"
run("/usr/bin/clang","-bundle",*arch,"-Wl,-no_uuid","-Wl,-undefined,error","-Wl,-dead_strip",
    "-Wl,-no_exported_symbols","-Wl,-map,"+str(linkmap),"-Wl,-no_adhoc_codesign",
    *objects.values(),nak,"-framework","Foundation","-framework","Metal",
    "-framework","CoreFoundation","-framework","IOKit","-o",bundle)
bundle.chmod(0o400)
syms = run("/usr/bin/nm","-m",bundle)
imports = set(run("/usr/bin/nm","-uj",bundle).splitlines())
libraries = run("/usr/bin/otool","-L",bundle).splitlines()[1:]
exports = run("/usr/bin/nm","-gjU",bundle)
check(not exports.strip(), "private implementation exported")
check(libraries and all(line.strip().startswith(("/usr/lib/","/System/Library/Frameworks/"))
                        for line in libraries), "non-system dependency")
check(not re.search(r"vulkan|spir[-_]?v|moltenvk|rm-fixture", "\n".join(libraries), re.I),
      "foreign dependency")
check(not re.search(r"\s_+(?:vk[A-Z_]|nvk_|spirv|spir_v|nm_fixture_|nm_rm_|nm2a_(?:record_|mock_|rm_mock_|cpu_|lower_|test_|schedule)|nm22_)",
                    syms), "foreign symbol or fallback")
check(not any(re.search(r"^_+(?:nm[23]|nvkmd|nvRm|nvrm_|nak_|nvmtl_)",s) for s in imports),
      "unresolved private dependency")
check({"_IOConnectCallMethod","_IOServiceOpen","_IOServiceClose"} <= imports, "missing IOKit edges")
for symbol in ["-[NVMTLDevice initWithAcceleratorPort:]","-[NVMTLManagedSession executeComputeCopy:input:error:]",
               "_nm3_compute","_nm3_policy","_nm3_prepare_image","_nm3_open","_nm3_exec_sync","_nm3_freeze_and_close",
               "_nm2a_rm_import","_nm2a_import","_nvmtl_record_fixture_compute","_nvmtl_encode_compute_readback",
               "_ga102_build_compute_qmd","_nak_fill_qmd","_nak_qmd_size_B",
               "_nm3r_open","_nm3q_open","_nm3q_exec","_nm3q_freeze","_nm3q_release","_nm3r_release",
               "_nm3_transport_open","_nm3_transport_idle_disable","_nm3_transport_close",
               "_nm3_transport_map_cpu","_nm3_transport_map_dma","_nm3_transport_unmap_cpu",
               "_nm3_transport_unmap_dma","_nm3_transport_free"]:
    check(any(line.endswith(" "+symbol) and "(undefined)" not in line for line in syms.splitlines()),
          "missing linked symbol " + symbol)
# Read the actual constant bytes at the symbol address, not just the source initializer.
def text_const(name, size):
    line = next(line for line in syms.splitlines() if line.endswith(" "+name))
    address = int(line.split()[0],16)
    data = bundle.read_bytes()
    magic,cpu,_,kind,ncmds,_,flags,_ = struct.unpack_from("<8I",data)
    check((magic,cpu,kind) == (0xfeedfacf,0x1000007,8) and flags & 0x80, "bundle header")
    off = 32
    for _ in range(ncmds):
        cmd,n = struct.unpack_from("<II",data,off)
        if cmd == 0x19 and data[off+8:off+24].rstrip(b"\0")==b"__TEXT":
            prot,sections = struct.unpack_from("<II",data,off+60)
            check(not (prot & 2), "writable text")
            for j in range(sections):
                start = off+72+80*j
                sect,seg,base,length,pos = struct.unpack_from("<16s16sQQI",data,start)
                if sect.rstrip(b"\0")==b"__const" and base <= address and address+size<=base+length:
                    i = pos+address-base
                    return data[i:i+size]
        off += n
    raise RuntimeError("constant not found "+name)
policy = struct.pack("<IB3xQQII",0x0301,0,0,0,0x10de,0x2206)
check(text_const("_nm3_policy",len(policy))==policy, "device not closed or endpoint changed")
check(text_const("_nm3_profile",len(profile))==profile, "submit profile changed")
check(text_const("_nvmtl_m2a_reference",len(receipt))==receipt,
      "receipt reference changed")
(out/"dependencies.txt").write_text("\n".join(libraries)+"\n")
(out/"symbols.txt").write_text(syms)
(out/"imports.txt").write_text("\n".join(sorted(imports))+"\n")
with (out/"assembly.txt").open("x") as dst:
    subprocess.run(["/usr/bin/otool","-tvV",str(bundle)],env=env,cwd=root,check=True,stdout=dst)
# Rust std in the pinned M1 libnak_rs.a loads CoreFoundation for its Darwin
# version query. No application object may call a loader, including via aliases.
loader = {"_dlopen", "_dlsym", "_dlerror", "_dlclose"}
for role, obj in objects.items():
    check(not (loader & set(run("/usr/bin/nm", "-uj", obj).splitlines())), "loader in " + role)
assembly = (out/"assembly.txt").read_text(errors="replace").splitlines()
raw = bundle.read_bytes()
link = linkmap.read_text(errors="replace")
allowed = {}
# Pin the original std archive member. RIP-relative displacements in the final
# functions change with preceding provider text, so verify those targets below.
member = "std-bd40bdc07610af03.std.e241b4b55307c00e-cgu.0.rcgu.o"
stdlib = subprocess.check_output(["/usr/bin/ar","-p",str(nak),member],env=env,cwd=root)
check(hashlib.sha256(stdlib).hexdigest() ==
      "879f4ab4bbe9610ca33e0f7ae4ddfb42a7d0a853be490704f36d1529f15262f7","Rust std source")
for suffix, extent in [
    ("platform_version6darwin8DeferredNCNvBE_18string_version_key0EEBK_",0x70),
    ("platform_version6darwin14lookup_version",0xae0)]:
    matches = re.findall(r"^0x([0-9A-Fa-f]+)\s+0x([0-9A-Fa-f]+)\s+\[\s*(\d+)\] (__R\w*"+suffix+r")$", link, re.M)
    check(len(matches)==1, "pinned std caller")
    start, length, idx, name = matches[0]
    check(re.search(r"^\[\s*"+idx+r"\] "+re.escape(str(nak)+"("+member+")")+r"$", link, re.M), "std origin")
    a, n = int(start,16), int(length,16)
    check(n == extent and a+n <= len(raw), "std function extent changed")
    allowed[name] = (a,a+n)
calls, lookups = [], []
for i,line in enumerate(assembly):
    if not line.endswith(tuple("symbol stub for: "+l for l in loader)):
        continue
    a = int(line.split()[0],16)
    caller = next((s for s,(lo,hi) in allowed.items() if lo <= a < hi),None)
    check(caller,"unaccounted loader call")
    check("callq" in line, "unexpected loader branch")
    calls.append([caller,line.strip()])
    if line.endswith("_dlsym"):
        lookups.extend(re.findall(r'literal pool for: "([^"]+)"', "\n".join(assembly[i-5:i])))
    if line.endswith("_dlopen"):
        block = "\n".join(assembly[i-17:i])
        hit = re.search(r"([0-9a-f]{16})\s+leaq\s+0x([0-9a-f]+)\(%rip\), %rsi",block)
        check(hit and "$0x42, %edx" in block, "unknown library argument")
        pos = int(hit.group(1),16)+7+int(hit.group(2),16)
        check(raw[pos:pos+66] == b"/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", "library target")
check([sum(line.endswith(f) for _,line in calls)
       for f in ("_dlopen","_dlsym","_dlerror","_dlclose")] == [1,16,16,2] and
      lookups==("CFRelease kCFAllocatorNull CFDataCreateWithBytesNoCopy CFPropertyListCreateWithData "
                "CFGetTypeID CFDictionaryGetTypeID kCFAllocatorNull CFStringCreateWithCStringNoCopy "
                "CFDictionaryGetValue CFGetTypeID CFStringGetTypeID CFStringGetCString "
                "CFRelease CFRelease CFRelease CFRelease").split(), "unapproved resolution")
check(not re.search(rb"(?i)vulkan|spir[-_]?v|vkQueue|nm_fixture",raw), "foreign library or symbol text")
(out/"rust-version.json").write_text(json.dumps(dict(calls=calls,lookups=lookups),indent=2)+"\n")
for path, digest in list(inputs.items()):
    pin(Path(path),digest)
(out/"inputs.json").write_text(json.dumps(inputs,sort_keys=True,indent=2)+"\n")
print("Private MH_BUNDLE",hashlib.sha256(bundle.read_bytes()).hexdigest(),
      "device=closed submit=false, static inspection only")
