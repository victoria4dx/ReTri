"""Exercise the production C build scheduler with tiny generated programs and a real compiler.

Only process launching/resource lookup are bridged to Python. Generation, cancellation,
receipts, repair, linking and publication run through runtime/gamebuild.c and the real cache.
No game assets or downloaded toolchains are needed (CC/CXX default to clang/clang++).
"""
import ctypes as ct
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent.parent
MINIZ = ROOT/'build/miniz'  # (gamebuild.c's iOS kit code links runtime/zipfile.c: miniz, tools/fetch_miniz.sh)
if not (MINIZ/'.fetched').exists():
    subprocess.run(['bash', str(ROOT/'tools/fetch_miniz.sh')], check=True)
BRIDGE = r'''
#include "platform.h"
#include <chrono>
#include <thread>
#include <filesystem>
#include <string>
#include <cstdio>
static std::string root;
static intptr_t (*start_cb)(const char *const *, const char *, bool);
static int (*wait_cb)(intptr_t, bool);
static void (*kill_cb)(intptr_t);
extern "C" void test_init(const char *r, intptr_t (*s)(const char *const *,const char *,bool),
                          int (*w)(intptr_t,bool), void (*k)(intptr_t)) { root=r;start_cb=s;wait_cb=w;kill_cb=k; }
extern "C" bool rt_resource(const char *,const char *dev,char *out,size_t n) {
    if(!dev)return false;
    std::string p=root+"/"+dev;
    return std::filesystem::exists(std::filesystem::u8path(p)) && snprintf(out,n,"%s",p.c_str())<(int)n;
}
extern "C" bool rt_dev_mode() { return false; }
extern "C" const char *rt_data_root() { return root.c_str(); }  // (the iOS kit cache; unused by GAMEBUILD_HOST)
extern "C" bool plat_remove_tree(const char *d) { std::error_code ec; std::filesystem::remove_all(std::filesystem::u8path(d), ec); return !ec; }
// (game_addresses.c: the fixture is LA's layout, no other game)
extern "C" const void *game_other_of(const char *) { return nullptr; }
extern "C" uint64_t game_other_sdk_base_of(const void *) { return 0x7004000000ull; }
extern "C" uint64_t plat_now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
extern "C" void plat_sleep_until_ns(uint64_t t) { auto now=plat_now_ns(); if(t>now)std::this_thread::sleep_for(std::chrono::nanoseconds(t-now)); }
extern "C" intptr_t plat_spawn(const char *const *a,const char *l,bool append) { return start_cb(a,l,append); }
extern "C" int plat_proc_wait(intptr_t p,bool block) { return wait_cb(p,block); }
extern "C" void plat_proc_kill(intptr_t p) { kill_cb(p); }
static uint64_t ram;  // (bytes; 0 unknown: runtime/gamebuild.c caps the biggest files the most)
extern "C" void test_set_ram(uint64_t b) { ram = b; }
extern "C" void plat_system_info(PlatSysInfo *si) { *si = PlatSysInfo{}; si->ram = ram; }
#include "gen/lasgen.h"
#include <cstring>
// The game code generator (runtime/gen/, in-process): a fixture writing three tiny files and a table per module
static int gen_runs, gen_asm_dyn;
extern "C" void test_gen_reset() { gen_runs = gen_asm_dyn = 0; }
extern "C" int test_gen_runs() { return gen_runs; }
extern "C" int test_gen_asm_dyn() { return gen_asm_dyn; }
extern "C" void lasgen_defaults(LasgenOptions *o) { *o = LasgenOptions{}; o->simd = "asm"; }
extern "C" bool lasgen_run(const LasgenOptions *o, char *why, size_t n) {
    __atomic_add_fetch(&gen_runs, 1, __ATOMIC_SEQ_CST);
    if (o->simd && !strcmp(o->simd, "asm") && o->dyn_base) __atomic_add_fetch(&gen_asm_dyn, 1, __ATOMIC_SEQ_CST);
    std::filesystem::path out = std::filesystem::u8path(o->outdir);
    std::filesystem::create_directories(out);
    for (int i = 0; i <= 3; i++) {
        if (o->cancel && *o->cancel) { snprintf(why, n, "%s: cancelled", o->name); return false; }
        char f[64], line[128];
        snprintf(f, sizeof f, i < 3 ? "%s_%03d.c" : "%s_table.c", o->name, i);
        FILE *fp = fopen((out / f).u8string().c_str(), "w");
        if (!fp) { snprintf(why, n, "%s: cannot write", o->name); return false; }
        if (i < 3) fprintf(fp, "int %s_%03d(void) { return %d; }\n", o->name, i, i);
        else fprintf(fp, "int %s_table(void) { return 3; }\n", o->name);
        if (i < 3 && !strcmp(o->name, "main")) {  // (three of the biggest files: gamebuild.c's HEAVY_UNIT `case`s)
            fputs("/*", fp);
            for (int k = 0; k < 6000; k++) fputs(" case ", fp);
            fputs("*/\n", fp);
        }
        fclose(fp);
        if (i == 3) break;
        snprintf(line, sizeof line, "%s: progress %d/3 files %d", o->name, i + 1, i + 1);
        o->log(o->ud, line);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return true;
}
'''

with tempfile.TemporaryDirectory() as temporary:
    tmp = Path(temporary).resolve()
    resources, game = tmp/'resources', tmp/'game'
    (resources/'runtime/hle').mkdir(parents=True)
    (resources/'tools').mkdir()
    (resources/'build').mkdir()
    (game/'exefs').mkdir(parents=True)
    for name in ('cpu.h','simd.h','simd_fp.h','gamelib.h'):
        (resources/'runtime'/name).write_text('/* fixture header */\n')
    (resources/'tools/gamelib_entry.c').write_text('int cache_entry(void) { return 0; }\n')
    (resources/'runtime/hle/hle_symbols.txt').write_text('fixture\n')
    main = b'NSO0' + bytes(0x3c) + bytes.fromhex('0123456789abcdef') + bytes(0x18) + b'fixture main'  # (the build ID: the library id)
    (game/'exefs/main').write_bytes(main)
    (game/'exefs/sdk').write_bytes(b'fixture sdk')
    cc = shlex.split(os.environ.get('CC','clang'))
    cxx = shlex.split(os.environ.get('CXX','clang++'))
    compiler = shutil.which(cc[0]); assert compiler
    relocated = tmp/'relocated'/Path(compiler).name
    os.environ['LARECOMP_CC'] = compiler
    if os.name == 'nt':
        stub=tmp/'stub.c'; stub.write_text('int fixture_export;\n')
        subprocess.run(cc+[str(stub),'-shared','-Wl,--out-implib,'+str(resources/'build/eowrecomp.dll.a'),
                           '-o',str(tmp/'stub.dll')],check=True)
    objects=[]
    inc=tmp/'inc'; inc.mkdir()  # (the generator's embedded data: the Makefile makes these from the real files)
    for name in ('hle_symbols.inc',): (inc/name).write_text('"fixture\\n"\n')
    for source in ('runtime/gamebuild.c','runtime/zipfile.c',str(MINIZ/'miniz.c')):
        obj=tmp/(Path(source).stem+'.o'); objects.append(str(obj))
        subprocess.run(cc+['-std=gnu11','-fPIC','-w','-Iruntime','-I'+str(inc),'-I'+str(MINIZ),'-DGAMELIB_ID="cache-fixture"',
                           '-DGAMELIB_CFLAGS="-O0 -fPIC"','-DGAMELIB_SHARED="-shared"',
                           '-c',source,'-o',str(obj)],cwd=ROOT,check=True)
    bridge=tmp/'bridge.cpp'; bridge.write_text(BRIDGE)
    libfile=tmp/('scheduler.dll' if os.name=='nt' else 'scheduler.so')
    subprocess.run(cxx+['-shared','-fPIC','-pthread','-std=c++17','-Iruntime','-x','c++',str(bridge),
                        'runtime/build_cache.cpp','-x','none',*objects,'-o',str(libfile)]+
                   (['-Wl,--export-all-symbols'] if os.name=='nt' else []),cwd=ROOT,check=True)
    dll_search = os.add_dll_directory(str(Path(compiler).parent)) if os.name == 'nt' else None
    library=ct.CDLL(str(libfile))
    SPAWN=ct.CFUNCTYPE(ct.c_ssize_t,ct.POINTER(ct.c_char_p),ct.c_char_p,ct.c_bool)
    WAIT=ct.CFUNCTYPE(ct.c_int,ct.c_ssize_t,ct.c_bool)
    KILL=ct.CFUNCTYPE(None,ct.c_ssize_t)
    PROGRESS=ct.CFUNCTYPE(None,ct.c_double,ct.c_char_p)
    CANCEL=ct.CFUNCTYPE(ct.c_bool)
    class Options(ct.Structure):
        _fields_=[('progress',PROGRESS),('jobs',ct.c_int),('cancelled',CANCEL),
                  ('target',ct.c_int),('ios_kit',ct.c_void_p)]  # (GAMEBUILD_HOST, no kit)
    processes={}; launched=[]; next_id=0; fail_compile=False; fail_link=False
    heavy={}; most_heavy=0  # (compiles of the biggest files, main_00x, running: the most at once)
    small={}; most_beside=0  # (the other compiles; the most big ones while one runs)
    # The finishes the scheduler sees, when gated: one a pass of its loop (progress() ends each), the small files first,
    # the big ones once every small one has started and finished. Then what may run together does, however long the
    # compiles take: by their real finishes the order was the runner's (six small ones finishing in one 50 ms pass on a
    # Mac, one by one on windows-arm64, (10, 0) starting the third big one beside two of them or none).
    gate=False; finished_this_pass=False; smalls_started=0; peak=0  # (peak: tenths of a GB counted, two big ones or more)
    @SPAWN
    def spawn(args, log, append):
        global next_id, fail_compile, fail_link
        command=[];i=0
        while args[i]: command.append(args[i].decode()); i+=1
        launched.append(command.copy())
        # The relocated compiler has identical bytes; invoke the installed copy with its platform resources.
        if command[0] == str(relocated): command[0] = compiler
        elif (fail_compile and '-c' in command) or (fail_link and '-c' not in command):
            fail_compile=fail_link=False
            command=[sys.executable,'-c','import sys;print("synthetic failure");sys.exit(7)']
        big=any(a.endswith(('main_000.c','main_001.c','main_002.c')) for a in command)
        stream=open(log.decode(),'ab' if append else 'wb')
        try:
            p=subprocess.Popen(command,stdout=stream,stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0,
                start_new_session=os.name!='nt')
        finally: stream.close()
        next_id+=1; processes[next_id]=p
        global most_heavy,most_beside,smalls_started,peak
        if big: heavy[next_id]=True; most_heavy=max(most_heavy,len(heavy))
        elif '-c' in command: small[next_id]=True; smalls_started+=1
        if small: most_beside=max(most_beside,len(heavy))
        if len(heavy)>=2: peak=max(peak,len(heavy)*30+len(small)*5)  # (gamebuild.c's HEAVY_TENTHS, SMALL_TENTHS)
        return next_id
    @WAIT
    def wait(pid,block):
        global finished_this_pass
        if gate and not block and (pid in heavy or pid in small) and (finished_this_pass or
                pid in heavy and (small or smalls_started<6)):  # (6: the entry, main_table, sdk_000-002, sdk_table)
            return -1
        p=processes[pid]; result=p.wait() if block else p.poll()
        if result is None:return -1
        if pid in heavy or pid in small: finished_this_pass=True
        del processes[pid];heavy.pop(pid,None);small.pop(pid,None);return result
    @KILL
    def kill(pid):
        p=processes.pop(pid);heavy.pop(pid,None);small.pop(pid,None)
        if p.poll() is None:
            if os.name=='nt': subprocess.run(['taskkill','/PID',str(p.pid),'/T','/F'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            else: os.killpg(p.pid,signal.SIGKILL)
        p.wait()
    @PROGRESS
    def progress(fraction,step):
        global finished_this_pass
        finished_this_pass=False
    cancel_enabled=True
    work=game/'.gamebuild'
    @CANCEL
    def cancelled():
        return (cancel_enabled and (work/'main.generation').exists() and (work/'sdk.generation').exists()
                and len(list(work.glob('*.receipt')))>=2)
    options=Options(progress,1,cancelled)
    library.test_init.argtypes=[ct.c_char_p,SPAWN,WAIT,KILL]
    library.test_init(str(resources).encode(),spawn,wait,kill)
    library.gamebuild_run.argtypes=[ct.c_char_p,ct.POINTER(Options),ct.c_void_p,ct.c_size_t]
    library.gamebuild_run.restype=ct.c_bool
    why=ct.create_string_buffer(1024)
    def run():
        launched.clear();why.value=b'';library.test_gen_reset()
        return library.gamebuild_run(str(game).encode(),ct.byref(options),why,len(why))
    def compiles(): return [a for a in launched if '-c' in a]
    def generators(): return [None]*library.test_gen_runs()  # (runs of the in-process generator)
    try:
        assert not run() and b'cancelled' in why.value,why.value
        assert (work/'in-progress').exists()
        saved=len(list(work.glob('*.receipt'))); assert 0<saved<9
        cancel_enabled=False
        assert run(),why.value
        assert not generators() and len(compiles())==10-saved
        assert not (work/'main').exists() and not (work/'sdk').exists() and not (work/'in-progress').exists()
        output=next(p for p in game.glob('eowgame.*') if p.suffix!='.id')
        before=hashlib.sha256(output.read_bytes()).digest()
        (work/'main_000.o').write_bytes(b'corrupt')
        assert run(),why.value
        assert len(compiles())==2 and len(generators())==2
        (work/'main').mkdir()
        (work/'main/main_000.c').write_text('corrupt source\n')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1
        before=hashlib.sha256(output.read_bytes()).digest() # PE link timestamps may differ after a successful relink
        fail_link=True
        assert not run() and b'link' in why.value,why.value
        assert not (work/'in-progress').exists()
        assert hashlib.sha256(output.read_bytes()).digest()==before
        (work/'sdk_000.o').write_bytes(b'corrupt')
        fail_compile=True
        assert not run(),why.value
        assert hashlib.sha256(output.read_bytes()).digest()==before
        assert run(),why.value
        assert len(compiles())==2 and not generators()
        (game/'exefs/main').write_bytes(main+b'changed input')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1
        relocated.parent.mkdir()
        shutil.copy(compiler, relocated) # contents/mode only; macOS system file flags are not part of the identity
        os.environ['LARECOMP_CC'] = str(relocated)
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==1 # moving the same binary does not recompile every object
        (resources/'runtime/cpu.h').write_text('/* changed header */\n')
        assert run(),why.value
        assert len(generators())==2 and len(compiles())==9
        # the biggest files one at a time where RAM is short or unknown (all three would start together slowest first)
        options.jobs=4;most_heavy=smalls_started=0;gate=True
        (resources/'runtime/cpu.h').write_text('/* changed header again */\n')
        assert run(),why.value
        assert len(compiles())==9 and most_heavy==1,most_heavy
        library.test_set_ram.argtypes=[ct.c_uint64]
        # (RAM GB - 3 counting 3 GB for each big file and 0.5 GB for each other job: peak, at most the budget)
        for jobs,gb,most,beside,budget in ((4,7,1,1,40),  # known and short: one
                                           (4,9,2,1,60),   # one beside the other files, two once only they are left
                                           (4,10,2,2,70),  # two beside the other files
                                           (10,0,3,3,100),  # RAM unknown: as if jobs GB, launcher.mm's (three beside two)
                                           (10,64,3,3,None)):  # RAM to spare: no limit
            options.jobs=jobs;most_heavy=most_beside=smalls_started=peak=0;library.test_set_ram(gb<<30)
            (resources/'runtime/cpu.h').write_text('/* changed header, %d jobs, %d GB */\n'%(jobs,gb))
            assert run(),why.value
            assert len(compiles())==9 and smalls_started==6,(jobs,gb,len(compiles()),smalls_started)
            assert (most_heavy,most_beside)==(most,beside) and (budget is None or peak<=budget),(jobs,gb,most_heavy,most_beside,peak)
            assert (jobs,gb)!=(10,0) or peak==100,peak  # (the third big one waits for the other files to be two)
        gate=False
        print('Build scheduler: cancellation/resume, cleanup, repair, failed-build preservation, compiler relocation, invalidation and the cap on the biggest files passed')
    finally:
        for pid in list(processes): kill(pid)
        if os.name=='nt':
            import _ctypes
            _ctypes.FreeLibrary(library._handle)
            dll_search.close()
