`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_mmio.v - register window of the TDM mixer (the stage-1 map).

   0 0xE0 W voice/word index (STATE_AW bits), R the index
   1 0xE4 W shadow data,               R the shadow
   2 0xE8 R status: bit0 busy, bit1 pending, bits 23:8 dropped
   3 0xEC W commit (write 1): copy the shadow to the state word when the engine is idle,
                             R bit0 commit pending
   4 0xF0 W ctrl: bit0 enable (0 mutes the output)
   5 0xF4 W engine: bit0 clears the frame counter
   6 0xF8 R live position of the selected voice (word 0 of the state)
   7 0xFC R accepted frames

 Every commit goes through the one-entry pending slot and captures idx/shadow at the
 commit, never the live registers. It is applied in the cycle after the engine goes
 idle; the engine registers the state address one cycle later and samples the RAM on
 the following edge, so the next frame always reads the committed word. The CPU polls
 bit1 of the status (or bit0 of 0xEC) before reusing the shadow.
*/
module mixer_mmio #(
	parameter VOICES    = 32,
	parameter SAMPLE_AW = 10,
	parameter STATE_AW  = 9
) (
	input  wire clk,
	input  wire reset,
	input  wire tick,

	input  wire sel,
	input  wire we,
	input  wire [2:0] addr,
	input  wire [31:0] wdat,
	output reg  [31:0] rdat,

	input  wire smp_we,
	input  wire [SAMPLE_AW-1:0] smp_addr,
	input  wire [15:0] smp_data,

	output wire signed [15:0] out_l,
	output wire signed [15:0] out_r,
	output wire out_valid,
	input  wire out_ready,
	output wire busy,
	output wire [31:0] frames,
	output wire [15:0] dropped
);
	reg [STATE_AW-1:0] idx;
	reg [31:0] shadow;
	reg pending;
	reg [STATE_AW-1:0] idx_pend;
	reg [31:0] shadow_pend;
	reg ctrl_en;

	reg cfg_we;
	reg [STATE_AW-1:0] cfg_addr;
	reg [31:0] cfg_data;

	wire core_busy;
	wire [31:0] core_frames;
	wire [15:0] core_dropped;
	wire signed [15:0] core_l, core_r;
	wire core_valid;

	mixer_tdm_bram #(.VOICES(VOICES), .SAMPLE_AW(SAMPLE_AW), .STATE_AW(STATE_AW)) core (
		.clk(clk), .reset(reset), .tick(tick),
		.cfg_we(cfg_we), .cfg_addr(cfg_addr), .cfg_data(cfg_data),
		.smp_we(smp_we), .smp_addr(smp_addr), .smp_data(smp_data),
		.out_l(core_l), .out_r(core_r), .out_valid(core_valid),
		.out_ready(out_ready), .frames(core_frames), .busy(core_busy),
		.dropped(core_dropped)
	);

	assign busy = core_busy;
	assign frames = core_frames;
	assign dropped = core_dropped;
	assign out_l = ctrl_en ? core_l : 16'sd0;
	assign out_r = ctrl_en ? core_r : 16'sd0;
	assign out_valid = core_valid;


	always @(posedge clk) begin
		cfg_we <= 1'b0;
		if (reset) begin
			idx <= 0;
			shadow <= 0;
			pending <= 0;
			idx_pend <= 0;
			shadow_pend <= 0;
			ctrl_en <= 1;
		end else begin
			if (sel && we) begin
				case (addr)
					3'd0: idx <= wdat[STATE_AW-1:0];
					3'd1: shadow <= wdat;
					3'd3: begin
						/* capture now; the engine state is written by the slot below */
						pending <= 1'b1;
						idx_pend <= idx;
						shadow_pend <= shadow;
					end
					3'd4: ctrl_en <= wdat[0];
					3'd5: ;
					default: ;
				endcase
			end

			/* the pending word is applied as soon as the engine is idle; the engine
			   registers the address one cycle later, so the RAM write lands before the
			   first state read of the next frame */
			if (pending && !core_busy) begin
				cfg_we <= 1'b1;
				cfg_addr <= idx_pend;      /* the values captured at the commit, not the live ones */
				cfg_data <= shadow_pend;
				/* a commit in this very cycle refills the slot, it must not be lost */
				pending <= (sel && we && (addr == 3'd3));
			end
		end
	end

	always @(*) begin
		case (addr)
			3'd0: rdat = idx;
			3'd1: rdat = shadow;
			3'd2: rdat = {8'd0, core_dropped, 6'd0, pending, core_busy};
			3'd3: rdat = {31'd0, pending};
			3'd4: rdat = {31'd0, ctrl_en};
			3'd5: rdat = 32'd0;
			3'd6: rdat = 32'd0;
			default: rdat = core_frames;
		endcase
	end
endmodule
