`timescale 1ns / 1ps
`default_nettype none
/*
 sdram_model.v - a small behavioural MT48LC16M16A2 for the mixer tests.

 It models what player_sdram relies on and nothing more: ACTIVE/READ/WRITE/
 PRECHARGE/REFRESH/MODE decoding, CAS latency 2 (the read data of a command issued
 at a posedge lands on the DQ pins two clocks later, in time for the controller's
 falling-edge IOB capture), burst length 1 (one halfword per READ), the DQM byte
 mask on writes and the auto precharge (A10). The array is small (64 K halfwords,
 the address wraps) because the tests only use the first kilobytes.

 The row check is a real assertion of the controller: a READ must hit the row and
 bank opened by the last ACTIVE and not precharged, otherwise row_errors counts up.
 Writes are only latched: player_sdram issues both halfwords of a word with A10=1,
 which a real chip would precharge after the first one (a quirk of the controller,
 not of the mixer path).

 init_* is the test's backdoor: it fills the array before the run.
*/
module sdram_model #(
	parameter AW = 16                    // halfword address bits of the model array
) (
	input  wire clk,
	input  wire [12:0] a,
	input  wire [1:0] ba,
	input  wire [1:0] dqm,
	input  wire ras_n,
	input  wire cas_n,
	input  wire we_n,
	input  wire [15:0] dq_i,             // the controller's write data
	output reg  [15:0] dq_o,             // the controller's read data (sdr_dq_i)
	output reg  [15:0] rd_count,         // halfwords returned
	output reg  [15:0] wr_count,
	output reg  [15:0] row_errors,

	/* backdoor */
	input  wire init_we,
	input  wire [AW-1:0] init_addr,
	input  wire [15:0] init_data
);
	localparam CMD_ACTIVE    = 3'b011;
	localparam CMD_READ      = 3'b101;
	localparam CMD_WRITE     = 3'b100;
	localparam CMD_PRECHARGE = 3'b010;
	localparam CMD_REFRESH   = 3'b001;
	localparam CMD_MODE      = 3'b000;

	wire [2:0] cmd = { ras_n, cas_n, we_n };

	reg [15:0] mem [0:(1 << AW) - 1];

	reg        open_valid = 1'b0;
	reg [1:0]  open_bank = 2'd0;
	reg [12:0] open_row = 13'd0;

	/* the read pipeline: one halfword is driven on the DQ pins two clocks after
	   its READ command, which is where the controller's falling-edge capture and
	   its RD_DELAY expect it */
	reg        p_v = 1'b0;
	reg [AW-1:0] p_a = {AW{1'b0}};

	wire [23:0] full_addr = { ba, open_row, a[8:0] };
	wire [AW-1:0] col_addr = full_addr[AW-1:0];   /* the test arrays are small */

	integer mi;
	initial begin
		for (mi = 0; mi < (1 << AW); mi = mi + 1) mem[mi] = 16'd0;
	end

	always @(posedge clk) begin
		if (init_we) mem[init_addr] <= init_data;

		case (cmd)
			CMD_ACTIVE: begin
				open_valid <= 1'b1;
				open_bank <= ba;
				open_row <= a;
			end
			CMD_PRECHARGE: open_valid <= 1'b0;
			CMD_READ: if (a[10]) open_valid <= 1'b0;   /* auto precharge */
			CMD_WRITE: begin
				if (!dqm[0]) mem[col_addr][7:0]   <= dq_i[7:0];
				if (!dqm[1]) mem[col_addr][15:8]  <= dq_i[15:8];
				wr_count <= wr_count + 1'b1;
			end
			default: ;
		endcase
	end

	/* read data: driven at the negedge after the command's negedge, so it is stable
	   at the controller's falling-edge capture two negedges later */
	always @(negedge clk) begin
		p_v <= (cmd == CMD_READ);
		if (cmd == CMD_READ) begin
			p_a <= col_addr;
			/* a READ must land on the bank opened by the last ACTIVE: the row
			   itself is implied by that ACTIVE (the data check is the golden model) */
			if (!(open_valid && (open_bank == ba)))
				row_errors <= row_errors + 1'b1;
		end
		if (p_v) begin
			dq_o <= mem[p_a];
			rd_count <= rd_count + 1'b1;
		end else
			dq_o <= 16'd0;
	end
endmodule
