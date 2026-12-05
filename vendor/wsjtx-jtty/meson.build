# WSJT-X 3.3's JTTY receiver (Fortran) → ionospotter-jttyd, a helper fed a dial's
# audio on stdin as long as it runs (JTTY is asynchronous: no cycles). The
# upstream files are never patched: warnings are silenced here. Built with
# the FT8 helper (the same Fortran compiler; -Dft8=disabled leaves both out).
ionospotter_jttyd = disabler()
ionospotter_sjtty = disabler()

if ft8_enabled
  jt_args = ['-w', '-O3', '-funroll-loops', '-fno-second-underscore', '-ffree-line-length-none',
             '-fallow-argument-mismatch', '-fno-range-check']
  jt_inc = include_directories('.', 'jtty', '77bit')
  # in the order the modules need each other (meson orders Fortran modules
  # itself; the list is the dependency resolution's, kept readable)
  jt_common = files(
    'jtty/jtty_tbcc_code_profile.f90', 'jtty/jtty_tbcc_list_decoder.f90', 'jtty/tbcc.f90',
    'jtty/jtty_tbcc_decoder.f90', 'jtty/jtty_payload_correlators.f90',
    '77bit/packjt77_schema.f90', '77bit/packjt77_grammar.f90', '77bit/packjt77.f90',
    'jtty/jtty_source_codec.f90', 'jtty/jtty_mod.f90', 'jtty/jtty_fec_mod.f90', 'fftw3mod.f90',
    'jtty/jtty_mdecode.f90', 'jtty/jtty_receive_context.f90', 'jtty/jtty_filler.f90',
    'jtty/ana64a.f90', 'chkcall.f90', 'db.f90', 'four2a.f90', 'jtty/gen_syncwave.f90',
    'jtty/jtty_peakup.f90', 'jtty/subtract_jtty.f90', 'twkfreq.f90', 'jtty/gen_jttywave.f90',
    'gfsk_pulse.f90',
  )
  jt_lib = static_library('wsjtx-jtty', jt_common,
    fortran_args : jt_args, include_directories : jt_inc,
    dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'])

  # the helper: ours, in C, on the receive context's C entry points
  ionospotter_jttyd = executable('ionospotter-jttyd', 'jttyd_main.c',
    c_args : ['-w'], link_with : jt_lib, link_language : 'fortran',
    dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'], install : true)

  # upstream's sjtty (a message as a JTTY WAV, with noise): test-only, so the
  # gate synthesizes signals with WSJT-X's own modulator
  ionospotter_sjtty = executable('ionospotter-sjtty', 'jtty/sjtty.f90', 'wavhdr.f90', 'gran.c', 'ft8/watterson.f90',
    fortran_args : jt_args, c_args : ['-w'], include_directories : jt_inc,
    link_with : jt_lib, dependencies : [fftw3f_dep, m_dep],
    override_options : ['warning_level=0'])
endif
