#!/usr/bin/env python3
"""Host test of kern.fuxi_stall (the last part of package/BootProcessProbe.c)."""
import pathlib, subprocess, tempfile
P = pathlib.Path(__file__).resolve().parent.parent / 'package'
code = (P / 'BootProcessProbe.c').read_text().split('// ---- kern.fuxi_stall', 1)[1]
drop = ('#include', 'extern volatile uint32_t native_', 'extern kern_return_t kernel_thread_start')
code = '//' + '\n'.join(l for l in code.splitlines() if not l.startswith(drop)) + '\n'
with tempfile.TemporaryDirectory() as d:
    pathlib.Path(d, 'stall_code.inc').write_text(code)
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Werror', '-Wno-tautological-pointer-compare', '-Wno-pointer-bool-conversion', '-fsanitize=address,undefined',
                    '-I', d, '-o', d + '/t', str(P / 'tests/stall_host.c')], check=True)
    subprocess.run([d + '/t'], check=True, timeout=30)
print('stall recorder: ok')
