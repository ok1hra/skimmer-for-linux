# WSJT-X's FT8/FT4 decoders (Fortran) → ionospotter-ft8d, a helper program like
# ionospotter-wsprd. VENDOR.md records the subset and why. The upstream files are
# never patched: warnings are silenced here. Without a Fortran compiler (or
# with -Dft8=disabled) nothing here is built and FT8 is simply not there.
ft8_enabled = false
ionospotter_ft8d = disabler()
ionospotter_ft8code = disabler()
ionospotter_ft4code = disabler()
ionospotter_osd_test = disabler()

if add_languages('fortran', required : get_option('ft8'), native : false)
  ft8_enabled = true
  # -O3 -funroll-loops: the decoder's time is the LDPC code's ordered-statistics
  # search (osd174_91, mrbencode91: 70–80 % of a cycle) — tight integer loops
  # that -O2 leaves alone. Measured 2026-12-05 on a busy recorded 40 m (11
  # cycles, the same 175 messages): 863 → 507 ms of CPU a cycle at depth 2,
  # 1954 → 1151 ms at depth 3 (1.7×). -march=x86-64-v3, -flto and SSE4.2 gave
  # nothing more; -Ofast 8 % for other arithmetic — left out.
  ft_args = ['-w', '-O3', '-funroll-loops', '-fno-second-underscore', '-ffree-line-length-none',
             '-fallow-argument-mismatch', '-fno-range-check']
  ft_inc = include_directories('.', 'ft8', 'ft4')

  # Everything the decoders (and the encoders the gate uses) reach. The
  # *_params.f90 / *_testmsg.f90 / pfx.f90 / fftw3.f03 files are only
  # INCLUDEd, never compiled on their own.
  ft_common = files(
    'timer_module.f90', 'shmem.f90', 'crc.f90', 'fftw3mod.f90', 'readwav.f90',
    '77bit/packjt77.f90', 'packjt.f90', 'chkcall.f90', 'fmtmsg.f90',
    'deg2grid.f90', 'grid2deg.f90', 'indexx.f90', 'init_random_seed.f90',
    'four2a.f90', 'db.f90', 'pctile.f90', 'peakup.f90', 'pltanh.f90',
    'polyfit.f90', 'determ.f90', 'shell.f90', 'smo121.f90', 'nuttal_window.f90',
    'bpdecode144.f90', 'ft2/gfsk_pulse.f90',
    'qra/q65/q65_set_list.f90',            # only for stdcall()
    'ft8/baseline.f90', 'ft8/decode174_91.f90', 'ft8/encode174_91.f90',
    'ft8/encode174_91_nocrc.f90', 'ft8/ft8apset.f90', 'ft8/ft8_a7.f90',
    'ft8/ft8_a8d.f90', 'ft8/ft8b.f90', 'ft8/ft8_downsample.f90',
    'ft8/gen_ft8wave.f90', 'ft8/genft8.f90', 'ft8/get_crc14.f90',
    'ft8/chkcrc14a.f90', 'ft8/get_spectrum_baseline.f90',
    'osd174_91_c.c',                       # ours: upstream's ft8/osd174_91.f90 in C, bit for bit (VENDOR.md)
    'ft8/subtractft8.f90', 'ft8/sync8.f90',
    'ft8/sync8d.f90', 'ft8/twkfreq1.f90',
    'ft4/ft4_baseline.f90', 'ft4/ft4_downsample.f90', 'ft4/gen_ft4wave.f90',
    'ft4/genft4.f90', 'ft4/get_ft4_bitmetrics.f90', 'ft4/getcandidates4.f90',
    'ft4/subtractft4.f90', 'ft4/sync4d.f90',
    'ft8_decode.f90', 'ft4_decode.f90',
    'wsjtx_stubs.c',                       # ours: boost crc + Qt shmem
  )
  ft_lib = static_library('wsjtx-ft', ft_common,
    fortran_args : ft_args, c_args : ['-w', '-O3'],      # never -ffast-math: osd174_91_c.c's sums are upstream's, in order
    include_directories : ft_inc,
    dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'])

  ionospotter_ft8d = executable('ionospotter-ft8d', 'ft8d_main.f90',
    fortran_args : ft_args, include_directories : ft_inc,
    link_with : ft_lib, dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'], install : true)

  # The gate osd-c: upstream's osd174_91.f90 as it is, beside ours compiled
  # under another name, on the same inputs.
  ionospotter_osd_test = executable('ionospotter-osd-test',
    ['osd_test.c', 'osd174_91_c.c', 'ft8/osd174_91.f90'],
    fortran_args : ft_args, c_args : ['-w', '-O3', '-Dosd174_91_=osd174_91_c_'],
    include_directories : ft_inc, link_with : ft_lib, link_language : 'fortran',
    dependencies : [fftw3f_dep, m_dep], override_options : ['warning_level=0'])

  # Upstream's ft8code / ft4code (the channel tones of a message): test-only,
  # so the gates synthesize signals without an encoder of our own.
  ionospotter_ft8code = executable('ionospotter-ft8code', 'ft8/ft8code.f90',
    fortran_args : ft_args, include_directories : ft_inc,
    link_with : ft_lib, dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'])
  ionospotter_ft4code = executable('ionospotter-ft4code', 'ft4/ft4code.f90',
    fortran_args : ft_args, include_directories : ft_inc,
    link_with : ft_lib, dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'])
endif
