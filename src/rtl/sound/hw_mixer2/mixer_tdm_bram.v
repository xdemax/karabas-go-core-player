`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_tdm_bram.v - spike model of the TDM voice mixer with the voice state in BRAM.

 One lane, one voice per slot. The point of this model is the AREA: the stage-1 voice
 bank kept the state in registers and did not scale past 8 voices; here 4 words per
 voice live in a 256x32 BRAM and the engine reads/writes them through a single port.

 Word layout per voice (word index = {voice, word[1:0]}):
   0: pos   (16.16, unsigned 24.8 usable)
   1: step  (16.16, signed)
   2: { gain_r[15:0], gain_l[15:0] }   Q8.8
   3: { flags[1:0], loop_end[11:0], loop_start[11:0] }  flags[0] = active

 The sample memory is a small BRAM for the spike; the real design reads SDRAM through
 the line cache with the same read contract (req/addr -> rdata).
*/
module mixer_tdm_bram #(
	parameter VOICES    = 64,
	parameter SAMPLE_AW = 10,
	parameter STATE_AW  = 8
) (
	input  wire clk,
	input  wire reset,
	input  wire tick,                  // one clock per 48 kHz frame

	// CPU: write one state word
	input  wire cfg_we,
	input  wire [STATE_AW-1:0] cfg_addr,
	input  wire [31:0] cfg_data,

	// sample memory write (test bench / loader)
	input  wire smp_we,
	input  wire [SAMPLE_AW-1:0] smp_addr,
	input  wire [15:0] smp_data,

	output reg signed [15:0] out_l,
	output reg signed [15:0] out_r,
	output reg out_valid,
	output wire busy
);
	localparam [3:0] S_IDLE = 4'd0, S_RD = 4'd1, S_RDW = 4'd2, S_RD1 = 4'd3,
	                 S_FETCH = 4'd4, S_FW = 4'd5, S_F1 = 4'd6, S_FW2 = 4'd7,
	                 S_F2 = 4'd8, S_CALC = 4'd9, S_MAC = 4'd10, S_WR = 4'd11,
	                 S_NEXT = 4'd12;

	// ---- voice state BRAM (single read port, single write port) --------------
	reg [31:0] state_ram [0:(1 << STATE_AW) - 1];
	reg [31:0] state_rdata;
	reg [STATE_AW-1:0] state_raddr;

	reg        eng_we;
	reg [STATE_AW-1:0] eng_waddr;
	reg [31:0] eng_wdata;

	wire        st_we    = eng_we | cfg_we;
	wire [STATE_AW-1:0] st_waddr = eng_we ? eng_waddr : cfg_addr;
	wire [31:0] st_wdata = eng_we ? eng_wdata : cfg_data;

	always @(posedge clk) begin
		if (st_we) state_ram[st_waddr] <= st_wdata;
		state_rdata <= state_ram[state_raddr];
	end

	// ---- sample memory -------------------------------------------------------
	reg [15:0] smp_ram [0:(1 << SAMPLE_AW) - 1];
	reg [15:0] smp_rdata;
	reg [SAMPLE_AW-1:0] smp_raddr;

	always @(posedge clk) begin
		if (smp_we) smp_ram[smp_addr] <= smp_data;
		smp_rdata <= smp_ram[smp_raddr];
	end

	// ---- engine --------------------------------------------------------------
	reg [3:0] st;
	reg [5:0] v;                       // voice under work (up to 64)
	reg [1:0] rd;                      // state word

	reg tick_latch;
	reg [31:0] pos, step;
	reg signed [15:0] gl, gr;
	reg [11:0] loop_s, loop_e;
	reg [1:0] flags;

	reg [SAMPLE_AW-1:0] idx, idx1;
	reg signed [15:0] s0, s1;
	reg signed [16:0] diff;
	reg signed [15:0] s;
	reg [15:0] frac;
	reg signed [31:0] acc_l, acc_r;
	reg signed [31:0] prod_l, prod_r;

	assign busy = (st != S_IDLE);

	wire [STATE_AW-1:0] base = {v, 2'b00};

	always @(posedge clk) begin
		if (reset) begin
			st <= S_IDLE;
			tick_latch <= 1'b0;
			eng_we <= 1'b0;
			out_valid <= 1'b0;
			out_l <= 0;
			out_r <= 0;
			v <= 0; rd <= 0;
			acc_l <= 0; acc_r <= 0;
			state_raddr <= 0;
			smp_raddr <= 0;
		end else begin
			eng_we <= 1'b0;
			out_valid <= 1'b0;
			if (tick) tick_latch <= 1'b1;

			case (st)
				S_IDLE: begin
					if (tick_latch) begin
						v <= 0;
						rd <= 0;
						acc_l <= 0;
						acc_r <= 0;
						tick_latch <= 1'b0;
						st <= S_RD;
					end
				end

				S_RD: begin
					state_raddr <= base + {2'b00, rd};
					st <= S_RDW;
				end

				S_RDW: st <= S_RD1;

				S_RD1: begin
					case (rd)
						2'd0: pos <= state_rdata;
						2'd1: step <= state_rdata;
						2'd2: {gr, gl} <= state_rdata;
						default: begin
							loop_s <= state_rdata[11:0];
							loop_e <= state_rdata[23:12];
							flags <= state_rdata[25:24];
						end
					endcase
					if (rd == 2'd3) st <= S_FETCH;
					else begin rd <= rd + 1'b1; st <= S_RD; end
				end

				S_FETCH: begin
					idx <= pos[16 +: SAMPLE_AW];
					smp_raddr <= pos[16 +: SAMPLE_AW];
					st <= S_FW;
				end

				S_FW: st <= S_F1;

				S_F1: begin
					s0 <= smp_rdata;
					idx1 <= idx + 1'b1;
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
					diff = $signed(s1) - $signed(s0);
					s = s0 + (($signed(diff) * $signed({1'b0, frac})) >>> 16);
					prod_l <= s * (gl >>> 8);
					prod_r <= s * (gr >>> 8);
					if (!step[31]) begin
						pos <= pos + step;
						if (loop_e != 12'd0 && (pos + step) >= ({4'd0, loop_e, 16'd0}))
							pos <= (pos + step) - ({4'd0, (loop_e - loop_s), 16'd0});
					end else begin
						pos <= pos + step;
						if (loop_e != 12'd0 && step != 32'd0 && (pos + step) < ({4'd0, loop_s, 16'd0}))
							pos <= (pos + step) + ({4'd0, (loop_e - loop_s), 16'd0});
					end
					st <= S_MAC;
				end

				S_MAC: begin
					if (flags[0]) begin
						acc_l <= acc_l + prod_l;
						acc_r <= acc_r + prod_r;
					end
					st <= S_WR;
				end

				S_WR: begin
					eng_we <= 1'b1;
					eng_waddr <= base;
					eng_wdata <= pos;
					st <= S_NEXT;
				end

				S_NEXT: begin
					if (v == VOICES - 1) begin
						out_l <= acc_l > 32'sd8388352 ? 16'sd32767 :
						         acc_l < -32'sd8388608 ? -16'sd32768 : acc_l[23:8];
						out_r <= acc_r > 32'sd8388352 ? 16'sd32767 :
						         acc_r < -32'sd8388608 ? -16'sd32768 : acc_r[23:8];
						out_valid <= 1'b1;
						st <= S_IDLE;
					end else begin
						v <= v + 1'b1;
						rd <= 2'd0;
						st <= S_RD;
					end
				end

				default: st <= S_IDLE;
			endcase
		end
	end
endmodule
