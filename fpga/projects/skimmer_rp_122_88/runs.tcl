# Implementation settings of the skimmer's bitstream (sourced by
# scripts/project.tcl after the strategies).
#
# power_opt_design: clock enables on the BRAMs and registers whose output
# nobody reads that cycle — the slots' DDS ROMs and the filters' memories
# run every clock (0.4, 2026-11-27: the board ran too hot with 0.3).
set_property STEPS.POWER_OPT_DESIGN.IS_ENABLED true [get_runs impl_1]
