`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_tdm_bram.v - TDM voice mixer, voice state in BRAM, one lane.

 M2a: pipelined state reads (one word per clock), sample reads, end/done,
 out_ready/backpressure and a frame counter. Still 16-bit samples only; the 8-bit
 path, the SDRAM line cache and the MMIO/commit live in the next steps.

 State word per voice (word index = {voice, word[2:0]}):
   0: pos   (16.16)
   1: step  (16.16, signed)
   2: { gain_r[15:0], gain_l[15:0] }         unsigned Q8.8, 0x8000 = centre
   3: { 8'b0, loop_end[11:0], loop_start[11:0] }
   4: { len[15:0], 12'b0, flags[3:0] }       flags: 0 active, 1 8-bit, 2 loop, 3 done
*/
module mixer_tdm_bram #(
	parameter VOICES    = 64,
	parameter SAMPLE_AW = 10,
	parameter STATE_AW  = 9
) (
	input  wire clk,
	input  wire reset,
	input  wire tick,

	input  wire cfg_we,
	input  wire [STATE_AW-1:0] cfg_addr,
	input  wire [31:0] cfg_data,

	input  wire smp_we,
	input  wire [SAMPLE_AW-1:0] smp_addr,
	input  wire [15:0] smp_data,

	output reg signed [15:0] out_l,
	output reg signed [15:0] out_r,
	output reg out_valid,
	input  wire out_ready,
	output reg [31:0] frames,
	output wire busy,
	output reg [15:0] dropped
);
	localparam [4:0] S_IDLE = 4'd0, S_RD = 4'd1, S_RDW = 4'd2, S_DEC = 4'd3,
	                 S_DEC2 = 4'd4, S_FETCH = 4'd5, S_FW = 4'd6, S_F1 = 4'd7,
	                 S_FW2 = 4'd8, S_F2 = 4'd9, S_CALC = 5'd10, S_NORM = 5'd11,
	                 S_MAC = 5'd12, S_WR = 5'd13, S_WR2 = 5'd14, S_NEXT = 5'd15,
	                 S_OUT = 5'd16;

	// ---- voice state BRAM ---------------------------------------------------
	reg [31:0] state_ram [0:(1 << STATE_AW) - 1];
	reg [31:0] state_rdata;
	reg [STATE_AW-1:0] state_raddr;

	reg        eng_we;
	reg [STATE_AW-1:0] eng_waddr;
	reg [31:0] eng_wdata;

	wire        st_we    = eng_we | cfg_we;
	wire [STATE_AW-1:0] st_waddr = eng_we ? eng_waddr : cfg_addr;
	wire [31:0] st_wdata = eng_we ? eng_wdata : cfg_data;

	integer ii;
	initial begin
		for (ii = 0; ii < (1 << STATE_AW); ii = ii + 1) state_ram[ii] = 32'd0;
	end

	always @(posedge clk) begin
		if (st_we) state_ram[st_waddr] <= st_wdata;
		state_rdata <= state_ram[state_raddr];
	end

	// ---- sample RAM ---------------------------------------------------------
	reg [15:0] smp_ram [0:(1 << SAMPLE_AW) - 1];
	reg [15:0] smp_rdata;
	reg [SAMPLE_AW-1:0] smp_raddr;

	always @(posedge clk) begin
		if (smp_we) smp_ram[smp_addr] <= smp_data;
		smp_rdata <= smp_ram[smp_raddr];
	end

	// ---- engine -------------------------------------------------------------
	reg [4:0] st;
	reg [6:0] v;
	reg [2:0] rd;
	reg tick_latch;

	reg [31:0] pos, step;
	reg [15:0] gl, gr;
	reg [11:0] loop_s, loop_e;
	reg [15:0] len;
	reg [3:0] flags;
	reg end_pending;
	reg [31:0] pos_t;
	reg [1:0] norm_i;

	reg [SAMPLE_AW-1:0] idx, idx1;
	reg signed [15:0] s0, s1;
	reg signed [17:0] s;
	reg signed [16:0] diff;
	reg [15:0] frac;
	reg signed [31:0] acc_l, acc_r;
	reg signed [31:0] prod_l, prod_r;

	assign busy = (st != S_IDLE);

	wire [STATE_AW-1:0] base = {v, 3'b000};
	wire [31:0] pos_next = pos + step;
	wire [31:0] loop_end_pos = {4'd0, loop_e, 16'd0};
	wire [31:0] len_pos      = {len, 16'd0};
	wire [31:0] loop_len_pos = {4'd0, (loop_e - loop_s), 16'd0};


	always @(posedge clk) begin
		if (reset) begin
			st <= S_IDLE;
			tick_latch <= 1'b0;
			eng_we <= 1'b0;
			out_valid <= 1'b0;
			out_l <= 0; out_r <= 0; frames <= 0; dropped <= 0;
			v <= 0; rd <= 0; acc_l <= 0; acc_r <= 0;
			state_raddr <= 0; smp_raddr <= 0;
		end else begin
			eng_we <= 1'b0;
			if (tick) begin
				if (tick_latch) dropped <= dropped + 1'b1;
				tick_latch <= 1'b1;
			end

			case (st)
				S_IDLE: if (tick_latch) begin
					v <= 0; rd <= 0;
					acc_l <= 0; acc_r <= 0;
					tick_latch <= 1'b0;
					st <= S_RD;
				end

				S_RD: begin
					state_raddr <= base;      // word 0
					st <= S_RDW;
				end

				S_RDW: begin
					rd <= 3'd0;
					st <= S_DEC;
				end

				S_DEC: begin
					case (rd)
						3'd0: pos <= state_rdata;
						3'd1: step <= state_rdata;
						3'd2: {gr, gl} <= state_rdata;
						3'd3: begin loop_s <= state_rdata[11:0]; loop_e <= state_rdata[23:12]; end
						default: begin
							len <= state_rdata[31:16];
							flags <= state_rdata[3:0];
							if (loop_e > state_rdata[31:16]) loop_e <= state_rdata[31:16];
						end
					endcase
					if (rd == 3'd4) begin
						if (!state_rdata[0]) st <= S_NEXT;   /* done/inactive: skip the voice */
						else st <= S_FETCH;
					end else begin
						state_raddr <= base + rd + 1'b1;
						st <= S_DEC2;
					end
				end

				S_DEC2: begin
					rd <= rd + 1'b1;
					st <= S_DEC;
				end

				S_FETCH: begin
					idx <= pos[16 +: SAMPLE_AW];
					smp_raddr <= pos[16 +: SAMPLE_AW];
					st <= S_FW;
				end

				S_FW: st <= S_F1;

				S_F1: begin
					s0 <= smp_rdata;
					if (flags[2] && loop_e > loop_s && (idx + 1'b1) >= loop_e) begin
						idx1 <= loop_s;
						smp_raddr <= loop_s;
					end else if (!flags[2] && (idx + 1'b1) >= len) begin
						idx1 <= idx;                       /* last sample: s1 = s0, no wrap noise */
						smp_raddr <= idx;
					end else begin
						idx1 <= idx + 1'b1;
						smp_raddr <= idx + 1'b1;
					end
					st <= S_FW2;
				end

				S_FW2: st <= S_F2;

				S_F2: begin
					s1 <= smp_rdata;
					frac <= pos[15:0];
					st <= S_CALC;
				end

				S_CALC: begin
					diff = s1 - s0;
					s = s0 + (($signed(diff) * $signed({1'b0, (frac >> 1)})) >>> 15);
					prod_l <= s * $signed({1'b0, gl[15:8]});
					prod_r <= s * $signed({1'b0, gr[15:8]});

					end_pending <= (!flags[2] && pos_next >= len_pos);
					pos_t <= pos_next;
					norm_i <= 2'd0;
					if (!flags[2] && pos_next >= len_pos) begin
						/* the current sample still plays; the voice goes idle after it */
						pos_t <= len_pos;
					end
					st <= S_NORM;
				end

				S_NORM: begin
					/* several subtracts, so |step| > loop length stays inside the loop */
					if (flags[2] && loop_e > loop_s && pos_t >= loop_end_pos && norm_i != 2'd3) begin
						pos_t <= pos_t - loop_len_pos;
						norm_i <= norm_i + 1'b1;
						st <= S_NORM;
					end else if (flags[2] && loop_e > loop_s && step[31] && pos_t < ({4'd0, loop_s, 16'd0}) && norm_i != 2'd3) begin
						pos_t <= pos_t + loop_len_pos;
						norm_i <= norm_i + 1'b1;
						st <= S_NORM;
					end else begin
						pos <= pos_t;
						st <= S_MAC;
					end
				end

				S_MAC: begin
					if (flags[0]) begin
						acc_l <= acc_l + prod_l;
						acc_r <= acc_r + prod_r;
					end
					if (end_pending) begin flags[0] <= 1'b0; flags[3] <= 1'b1; end
					st <= S_WR;
				end

				S_WR: begin
					eng_we <= 1'b1;
					eng_waddr <= base;
					eng_wdata <= pos;
					st <= end_pending ? S_WR2 : S_NEXT;
				end

				S_WR2: begin
					eng_we <= 1'b1;
					eng_waddr <= base + 3'd4;
					eng_wdata <= {len, 12'd0, flags};
					st <= S_NEXT;
				end

				S_NEXT: begin
					if (v == VOICES - 1) begin
						out_l <= acc_l > 32'sd8388352 ? 16'sd32767 :
						         acc_l < -32'sd8388608 ? -16'sd32768 : acc_l[23:8];
						out_r <= acc_r > 32'sd8388352 ? 16'sd32767 :
						         acc_r < -32'sd8388608 ? -16'sd32768 : acc_r[23:8];
						out_valid <= 1'b1;
						st <= S_OUT;
					end else begin
						v <= v + 1'b1;
						rd <= 3'd0;
						st <= S_RD;
					end
				end

				S_OUT: begin
					if (out_ready) begin
						out_valid <= 1'b0;
						frames <= frames + 1'b1;
						st <= S_IDLE;
					end
				end

				default: st <= S_IDLE;
			endcase
		end
	end
endmodule
