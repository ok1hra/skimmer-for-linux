`timescale 1 ns / 1 ps

// A slot's input: IN1 (din[15:0]) or IN2 (din[31:16]); a slot that is off
// gets zero, so its mixer and CIC stop toggling, and its DDS is held in
// reset (dds_rstn), so its ROM and DSPs stop too (0.4, 2026-11-27: the
// board ran too hot with 0.3). A slot switched on starts its DDS at phase
// 0 that cycle — slots switched on together (a phased pair) stay coherent.
module skr_insel
(
  input  wire        aclk,
  input  wire        run_n,
  input  wire        sel,
  input  wire        en,
  input  wire [31:0] din,
  output wire [15:0] dout,
  output wire        dds_rstn
);

  reg [15:0] int_data_reg;
  reg int_rstn_reg;

  always @(posedge aclk)
  begin
    int_data_reg <= ~en ? 16'd0 : sel ? din[31:16] : din[15:0];
    int_rstn_reg <= run_n & en;
  end

  assign dout = int_data_reg;
  assign dds_rstn = int_rstn_reg;

endmodule
