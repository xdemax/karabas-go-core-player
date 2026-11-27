`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_tdm_bram.v - TDM voice mixer, voice state in BRAM, one lane.

 M2a: pipelined state reads (one word per clock), sample reads, end/done,
 out_ready/backpressure and a frame counter. Still 16-bit samples only; the 8-bit
 path, the SDRAM line cache and the MMIO/commit live in the next steps.

 M2d: eight state words per voice. The ramp is applied per frame exactly as in
 fastmix.c: gain += delta before the MAC of the frame, and when the last ramp frame
 has been mixed the stored gain snaps to the target for the following frame
 (the MAC of the last ramp frame still uses the incremented gain).

 State word per voice (word index = {voice, word[2:0]}):
   0: pos   (16.16)
   1: step  (16.16, signed)
   2: { gain_r[15:0], gain_l[15:0] }   unsigned Q7.8 (host stores gain>>1);
                                       MAC = s * {1'b0, gain[15:7]}, so 0x8000
                                       means the full 0x10000 scale
   3: { loop_end[15:0], loop_start[15:0] }
   4: { len[15:0], 12'b0, flags[3:0] } flags: 0 active, 1 8-bit, 2 loop, 3 done
   5: { ramp_len[5:0], delta_r[12:0], delta_l[12:0] } ramp_len = frames left
   6: { target_l[15:0], target_r[15:0] }  stored Q7.8, used at ramp end
   7: reserved

 A second read port serves the MMIO window (live pos of the selected voice via the
 idle port A, live flags via port B), so the engine keeps its own port.
*/
module mixer_tdm_bram #(
	parameter VOICES    = 32,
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

	/* live read port for the MMIO window: word 0 of the selected voice on the idle
	   port A, word 4 (flags) on the second port */
	input  wire [STATE_AW-1:0] live_pos_addr,
	input  wire [STATE_AW-1:0] live_flags_addr,
	output reg  [31:0] live_pos,
	output wire [3:0] live_flags,
	input  wire clr_stats,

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
	                 S_MUL = 5'd12, S_MAC = 5'd13, S_WR = 5'd14,
	                 S_NEXT = 5'd16, S_OUT = 5'd17, S_WRG = 5'd18, S_WRR = 5'd19,
	                 S_WRT = 5'd20, S_WRF = 5'd21;

	// ---- voice state BRAM ---------------------------------------------------
	reg [31:0] state_ram [0:(1 << STATE_AW) - 1];
	reg [31:0] state_rdata;
	reg [STATE_AW-1:0] state_raddr;

	/* second read port: live flags (word 4) of the selected voice */
	reg [31:0] flags_rdata;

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
		flags_rdata <= state_ram[live_flags_addr];
	end

	assign live_flags = flags_rdata[3:0];

	// ---- sample RAM ---------------------------------------------------------
	reg [15:0] smp_ram [0:(1 << SAMPLE_AW) - 1];
	reg [15:0] smp_rdata;
	reg [SAMPLE_AW-1:0] smp_raddr;

	integer jj;
	initial begin
		for (jj = 0; jj < (1 << SAMPLE_AW); jj = jj + 1) smp_ram[jj] = 16'd0;
	end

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
	reg [15:0] loop_s, loop_e;
	reg [15:0] len;
	reg [3:0] flags;
	reg signed [12:0] ramp_dl, ramp_dr;
	reg [5:0] ramp_len;
	reg [15:0] tl, tr;              /* ramp target, stored Q7.8 */
	reg [15:0] gl_use, gr_use;      /* gain used by the MAC of this frame */
	wire signed [16:0] gl_add = $signed({1'b0, gl}) + $signed(ramp_dl);
	wire signed [16:0] gr_add = $signed({1'b0, gr}) + $signed(ramp_dr);
	wire [15:0] gl_sat = (gl_add < 0) ? 16'd0 : (gl_add > 17'sd65535 ? 16'hffff : gl_add[15:0]);
	wire [15:0] gr_sat = (gr_add < 0) ? 16'd0 : (gr_add > 17'sd65535 ? 16'hffff : gr_add[15:0]);
	reg end_pending;
	reg signed [32:0] pos_t;
	reg [2:0] norm_i;
	reg tick_d;

	reg [SAMPLE_AW-1:0] idx, idx1;
	reg signed [15:0] s0, s1;
	reg signed [17:0] s;
	reg signed [16:0] diff;
	reg [15:0] frac;
	reg signed [31:0] acc_l, acc_r;
	reg signed [31:0] prod_l, prod_r;

	/* gain used by the MAC this frame; on the last ramp frame the stored value
	   snaps to the target for the next frame (fastmix snap) */


	assign busy = (st != S_IDLE);

	wire [STATE_AW-1:0] base = {v, 3'b000};
	wire signed [32:0] pos_next = $signed({1'b0, pos}) + $signed(step);
	wire signed [32:0] loop_end_pos = $signed({1'b0, loop_e, 16'd0});
	wire signed [32:0] loop_start_pos = $signed({1'b0, loop_s, 16'd0});
	wire signed [32:0] loop_len_pos = $signed({1'b0, (loop_e - loop_s), 16'd0});
	wire signed [32:0] len_pos = $signed({1'b0, len, 16'd0});
	wire lp_ok = flags[2] && (loop_e > loop_s);
	wire [SAMPLE_AW:0] idx_p1 = {1'b0, idx} + 1'b1;
	wire signed [16:0] diff_w = s1 - s0;
	wire signed [33:0] lerp_p = diff_w * $signed({1'b0, (frac >> 1)});





	always @(posedge clk) begin
		if (reset) begin
			st <= S_IDLE;
			tick_latch <= 1'b0;
			eng_we <= 1'b0;
			out_valid <= 1'b0;
			out_l <= 0; out_r <= 0; frames <= 0; dropped <= 0;
			tick_d <= 1'b0;
			v <= 0; rd <= 0; acc_l <= 0; acc_r <= 0;
			state_raddr <= 0; smp_raddr <= 0;
			live_pos <= 0;
			tl <= 0; tr <= 0;
			ramp_dl <= 0; ramp_dr <= 0; ramp_len <= 0;
		end else begin
			eng_we <= 1'b0;
			tick_d <= tick;

			/* live pos of the selected voice on the idle engine port */
			if (st == S_IDLE) begin
				state_raddr <= live_pos_addr;
				live_pos <= state_rdata;
			end

			if (clr_stats) begin
				frames <= 0;
				dropped <= 0;
			end

			if (tick & ~tick_d) begin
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
						3'd3: {loop_e, loop_s} <= state_rdata;
						3'd4: begin
							begin : clamp_len
								reg [15:0] l;
								l = state_rdata[31:16];
								if (l > (1 << SAMPLE_AW)) l = (1 << SAMPLE_AW);
								len <= l;
								if (loop_e > l) loop_e <= l;
							end
							flags <= state_rdata[3:0];
						end
						3'd5: begin
							ramp_dl <= state_rdata[12:0];
							ramp_dr <= state_rdata[25:13];
							ramp_len <= state_rdata[31:26];
						end
						3'd6: {tl, tr} <= state_rdata;
						default: ;          /* word 7 is reserved */
					endcase
					if (rd == 3'd4) begin
						if (!state_rdata[0]) st <= S_NEXT;   /* done/inactive: skip the voice */
						else begin
							state_raddr <= base + 3'd5;      /* ramp word, then target */
							st <= S_DEC2;
						end
					end else if (rd == 3'd6) begin
						st <= S_FETCH;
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
					if (lp_ok && idx_p1 >= loop_e)
						smp_raddr <= loop_s;
					else if (!lp_ok && idx_p1 >= len)
						smp_raddr <= idx;                  /* last sample: s1 = s0 */
					else
						smp_raddr <= idx + 1'b1;
					st <= S_FW2;
				end

				S_FW2: st <= S_F2;

				S_F2: begin
					s1 <= smp_rdata;
					frac <= pos[15:0];
					st <= S_CALC;
				end

				S_CALC: begin
					s <= s0 + (lerp_p >>> 15);

					end_pending <= (!lp_ok && (pos_next >= len_pos || pos_next < 0));
					pos_t <= pos_next;
					norm_i <= 3'd0;
					if (!lp_ok && pos_next >= len_pos) pos_t <= len_pos;
					if (!lp_ok && pos_next < 0) pos_t <= 33'sd0;

					/* fastmix order: gain += delta before the MAC of this frame */
					if (ramp_len != 6'd0) begin
						if (ramp_len == 6'd1) begin
							/* the last ramp frame lands exactly on the target */
							gl_use <= tl; gr_use <= tr;
							gl <= tl; gr <= tr;
						end else begin
							gl_use <= gl_sat; gr_use <= gr_sat;
							gl <= gl_sat; gr <= gr_sat;
						end
						ramp_len <= ramp_len - 1'b1;
					end else begin
						gl_use <= gl;
						gr_use <= gr;
					end

					st <= S_MUL;
				end

				S_MUL: begin
					prod_l <= s * $signed({1'b0, gl_use[15:7]});
					prod_r <= s * $signed({1'b0, gr_use[15:7]});
					st <= S_NORM;
				end

				S_NORM: begin
					/* several subtracts, so |step| > loop length stays inside the loop
					   (up to 7x the loop length, the golden model mirrors this limit) */
					if (lp_ok && pos_t >= loop_end_pos && norm_i != 3'd7) begin
						pos_t <= pos_t - loop_len_pos;
						norm_i <= norm_i + 1'b1;
						st <= S_NORM;
					end else if (lp_ok && step[31] && pos_t < loop_start_pos && norm_i != 3'd7) begin
						pos_t <= pos_t + loop_len_pos;
						norm_i <= norm_i + 1'b1;
						st <= S_NORM;
					end else begin
						pos <= pos_t[31:0];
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
					st <= S_WRG;
				end

				S_WRG: begin
					eng_we <= 1'b1;
					eng_waddr <= base + 3'd2;
					eng_wdata <= {gr, gl};
					st <= S_WRR;
				end

				S_WRR: begin
					eng_we <= 1'b1;
					eng_waddr <= base + 3'd5;
					eng_wdata <= {ramp_len, ramp_dr, ramp_dl};
					st <= S_WRT;
				end

				S_WRT: begin
					eng_we <= 1'b1;
					eng_waddr <= base + 3'd6;
					eng_wdata <= {tl, tr};
					st <= end_pending ? S_WRF : S_NEXT;
				end

				S_WRF: begin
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
