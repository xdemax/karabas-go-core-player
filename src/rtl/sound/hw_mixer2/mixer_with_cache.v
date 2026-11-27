`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_with_cache.v - clean synthesis top of the TDM mixer with the sample line
 cache and the SDRAM arbiter (M3b-0).

 The core reads samples through the cache (USE_EXT_SAMPLES=1): the cache holds
 two 16-sample lines per voice in one RAMB16 and fills them with 8-word (32 B)
 SDRAM bursts through the audio master of mixer_sdram_arbiter. The cache's
 read latency is 2 clocks, which matches the core's existing fetch slots, so
 the engine keeps its per-voice clock count (see mixer_tdm_bram.v).

 Ports:
   MMIO        the stage-1 window 0xE0..0xFC (mixer_mmio.v)
   ld_*        the cache's second port: preload 8 words + tag of one line
               (sample loader / tests); ld_ready=0 means hold the request
   mem_*       SDRAM master of the arbiter: req + word address, grant, one
               valid/data pulse per returned 32-bit word (8-word read burst)
   out_*       mixed stereo frame with valid/ready backpressure
   busy/frames the engine state and the accepted frame counter
   miss_count/fill_timeout/aud_timeout   cache and arbiter status

 There are no test-only ports. The CPU master of the arbiter is tied off here;
 menu_soc/IT integration (the CPU side) is M3b-1. The cache write port, the
 sample-load port, does not touch the SDRAM path.
*/
module mixer_with_cache #(
	parameter VOICES          = 32,
	parameter VOICE_AW        = 5,      // VOICES = 1 << VOICE_AW
	parameter STATE_AW        = 9,
	parameter AW              = 24,     // sample address bits
	parameter CACHE_LAT       = 2,      // core fetch latency; mixer_line_cache is 2
	parameter PREFETCH_AHEAD  = 8,
	parameter FILL_TIMEOUT    = 1024,
	parameter CPU_MAX_STALL   = 32,
	parameter WATCHDOG_CLOCKS = 2048
) (
	input  wire clk,
	input  wire reset,
	input  wire tick,

	/* MMIO 0xE0..0xFC */
	input  wire sel,
	input  wire we,
	input  wire [2:0] addr,
	input  wire [31:0] wdat,
	output wire [31:0] rdat,

	/* cache load port */
	input  wire ld_we,
	input  wire [VOICE_AW-1:0] ld_voice,
	input  wire ld_slot,
	input  wire [2:0] ld_word,
	input  wire [31:0] ld_wdata,
	input  wire ld_tag_we,
	input  wire [AW-6:0] ld_tag,
	input  wire ld_valid,
	output wire ld_ready,

	/* status */
	input  wire clr_stats,
	output wire [15:0] miss_count,
	output wire fill_timeout,
	output wire aud_timeout,

	/* SDRAM master (read bursts of 8 words) */
	output wire mem_req,
	output wire [AW-2:0] mem_addr,
	input  wire mem_grant,
	input  wire mem_valid,
	input  wire [31:0] mem_rdata,

	/* mixed output */
	output wire signed [15:0] out_l,
	output wire signed [15:0] out_r,
	output wire out_valid,
	input  wire out_ready,
	output wire busy,
	output wire [31:0] frames,
	output wire [15:0] dropped
);
	/* core <-> cache */
	wire c_req, c_bwd, c_valid;
	wire [VOICE_AW-1:0] c_voice;
	wire [AW-1:0] c_addr, c_len, c_loop_s, c_loop_e;
	wire [15:0] c_data;

	/* cache <-> arbiter (audio master) */
	wire a_req, a_grant, a_rvalid;
	wire [AW-2:0] a_addr;
	wire [31:0] a_rdata;

	/* arbiter <-> SDRAM */
	wire arb_mem_req, arb_mem_we, arb_mem_burst;
	wire [AW-2:0] arb_mem_addr;
	wire [31:0] arb_mem_wdata;

	mixer_mmio #(
		.VOICES(VOICES), .SAMPLE_AW(10), .STATE_AW(STATE_AW),
		.VOICE_AW(VOICE_AW), .USE_EXT_SAMPLES(1), .EXT_AW(AW),
		.CACHE_LAT(CACHE_LAT)
	) u_mmio (
		.clk(clk), .reset(reset), .tick(tick),
		.sel(sel), .we(we), .addr(addr), .wdat(wdat), .rdat(rdat),
		.smp_we(1'b0), .smp_addr(10'd0), .smp_data(16'd0),
		.cs_req(c_req), .cs_voice(c_voice), .cs_addr(c_addr),
		.cs_bwd(c_bwd), .cs_len(c_len), .cs_loop_s(c_loop_s),
		.cs_loop_e(c_loop_e), .cs_data(c_data), .cs_valid(c_valid),
		.out_l(out_l), .out_r(out_r), .out_valid(out_valid),
		.out_ready(out_ready), .busy(busy), .frames(frames),
		.dropped(dropped)
	);

	mixer_line_cache #(
		.VOICES(VOICES), .VOICE_AW(VOICE_AW), .AW(AW),
		.PREFETCH_AHEAD(PREFETCH_AHEAD), .FILL_TIMEOUT(FILL_TIMEOUT)
	) u_cache (
		.clk(clk), .reset(reset),
		.req(c_req), .voice(c_voice), .addr(c_addr), .bwd(c_bwd),
		.smp_len(c_len), .loop_s(c_loop_s), .loop_e(c_loop_e),
		.data(c_data), .valid(c_valid),
		.mem_req(a_req), .mem_addr(a_addr), .mem_grant(a_grant),
		.mem_valid(a_rvalid), .mem_data(a_rdata),
		.fill_timeout(fill_timeout),
		.ld_we(ld_we), .ld_voice(ld_voice), .ld_slot(ld_slot),
		.ld_word(ld_word), .ld_wdata(ld_wdata), .ld_tag_we(ld_tag_we),
		.ld_tag(ld_tag), .ld_valid(ld_valid), .ld_ready(ld_ready),
		.clr_stats(clr_stats), .miss_count(miss_count)
	);

	mixer_sdram_arbiter #(
		.ADDR_W(AW-1), .BURST(8), .CPU_MAX_STALL(CPU_MAX_STALL),
		.WATCHDOG_CLOCKS(WATCHDOG_CLOCKS)
	) u_arb (
		.clk(clk), .reset(reset),
		.cpu_req(1'b0), .cpu_we(1'b0), .cpu_burst(1'b0),
		.cpu_addr({(AW-1){1'b0}}), .cpu_wdata(32'd0),
		.cpu_grant(), .cpu_rdata(), .cpu_rvalid(), .cpu_reject(),
		.cpu_timeout(),
		.aud_req(a_req), .aud_addr(a_addr), .aud_grant(a_grant),
		.aud_rdata(a_rdata), .aud_rvalid(a_rvalid),
		.aud_timeout(aud_timeout),
		.mem_req(arb_mem_req), .mem_we(arb_mem_we),
		.mem_addr(arb_mem_addr), .mem_wdata(arb_mem_wdata),
		.mem_burst(arb_mem_burst), .mem_grant(mem_grant),
		.mem_valid(mem_valid), .mem_rdata(mem_rdata), .busy()
	);

	assign mem_req  = arb_mem_req;
	assign mem_addr = arb_mem_addr;

	/* arb_mem_we/arb_mem_wdata/arb_mem_burst are write-path outputs of the
	   arbiter; the audio master only reads, so they stay unused here */
endmodule
