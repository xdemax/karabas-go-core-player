`timescale 1ns / 1ps
`default_nettype none
/*
 tb_sdram_top.v - the mixer with the REAL player_sdram controller and a behavioural
 SDRAM model: mixer_with_cache -> its arbiter -> player_sdram (accept/grant, CTI 010,
 refresh) -> sdram_model. tb_sdram.cpp drives the MMIO, the audio tick and the cache
 load port, and checks the frames against the golden model while the samples come
 out of the memory through real bursts (not the optimistic C model of tb_core_cache).

 The controller is instantiated with a short init (the test waits for ready) and the
 real refresh period, so the request/refresh interleaving of the accept path is
 exercised too.
*/
module tb_sdram_top #(
	parameter INIT_CLOCKS = 200,
	parameter REFRESH_CLOCKS = 560,
	parameter RD_DELAY = 4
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
	input  wire [4:0] ld_voice,
	input  wire ld_slot,
	input  wire [2:0] ld_word,
	input  wire [31:0] ld_wdata,
	input  wire ld_tag_we,
	input  wire [18:0] ld_tag,
	input  wire ld_valid,
	output wire ld_ready,

	input  wire clr_stats,
	output wire [15:0] miss_count,
	output wire fill_timeout,
	output wire aud_timeout,
	output wire enabled,

	/* mixed output */
	output wire signed [15:0] out_l,
	output wire signed [15:0] out_r,
	output wire out_valid,
	input  wire out_ready,
	output wire busy,
	output wire [31:0] frames,

	/* CPU master of the arbiter (the SoC's bridge drives it the same way) */
	input  wire cpu_req,
	input  wire cpu_we,
	input  wire cpu_burst,
	input  wire [22:0] cpu_addr,
	input  wire [31:0] cpu_wdata,
	input  wire [3:0] cpu_sel,
	output wire cpu_grant,
	output wire [31:0] cpu_rdata,
	output wire cpu_rvalid,
	output wire cpu_reject,

	/* SDRAM model status and backdoor */
	output wire sd_ready,
	output wire [15:0] rd_count,
	output wire [15:0] wr_count,
	output wire [15:0] row_errors,
	input  wire init_we,
	input  wire [15:0] init_addr,
	input  wire [15:0] init_data
);
	wire        mem_req, mem_we, mem_burst;
	wire [22:0] mem_addr;
	wire [31:0] mem_wdata;
	wire [3:0]  mem_sel;
	wire [2:0]  mem_cti;
	wire        mem_grant, mem_valid;
	wire [31:0] mem_rdata;

	wire        sd_we, sd_accept, sd_ack;
	wire [3:0]  sd_sel;
	wire [22:0] sd_adr;
	wire [2:0]  sd_cti;
	wire [31:0] sd_wdat, sd_dat;
	wire [12:0] sdr_a;
	wire [1:0]  sdr_ba, sdr_dqm;
	wire [15:0] sdr_dq_o, sdr_dq_oe_n, sdr_dq_i;
	wire        sdr_ras_n, sdr_cas_n, sdr_we_n;

	mixer_with_cache #(
		.VOICES(32), .STATE_AW(9), .AW(24), .CACHE_LAT(2),
		.PREFETCH_AHEAD(8), .FILL_TIMEOUT(1024),
		.BURST(8), .BURST_CLOCKS(28), .CPU_MAX_STALL(256),
		.WATCHDOG_CLOCKS(2048)
	) mixer (
		.clk(clk), .reset(reset), .tick(tick),
		.sel(sel), .we(we), .addr(addr), .wdat(wdat), .rdat(rdat),
		.ld_we(ld_we), .ld_voice(ld_voice), .ld_slot(ld_slot),
		.ld_word(ld_word), .ld_wdata(ld_wdata), .ld_tag_we(ld_tag_we),
		.ld_tag(ld_tag), .ld_valid(ld_valid), .ld_ready(ld_ready),
		.clr_stats(clr_stats), .miss_count(miss_count),
		.fill_timeout(fill_timeout), .aud_timeout(aud_timeout),
		.cpu_timeout(), .cpu_timeout_pulse(), .enabled(enabled),
		.cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_burst(cpu_burst),
		.cpu_addr(cpu_addr), .cpu_wdata(cpu_wdata), .cpu_sel(cpu_sel),
		.cpu_grant(cpu_grant), .cpu_rdata(cpu_rdata), .cpu_rvalid(cpu_rvalid),
		.cpu_reject(cpu_reject),
		.mem_req(mem_req), .mem_we(mem_we), .mem_addr(mem_addr),
		.mem_wdata(mem_wdata), .mem_sel(mem_sel), .mem_burst(mem_burst),
		.mem_cti(mem_cti), .mem_grant(mem_grant), .mem_valid(mem_valid),
		.mem_rdata(mem_rdata),
		.out_l(out_l), .out_r(out_r), .out_valid(out_valid),
		.out_ready(out_ready), .busy(busy), .frames(frames),
		.dropped()
	);

	/* the arbiter's memory port is the wishbone master of the controller */
	assign sd_we  = mem_we;
	assign sd_sel = mem_sel;
	assign sd_adr = mem_addr;
	assign sd_cti = mem_cti;
	assign sd_wdat = mem_wdata;
	assign mem_grant = sd_accept;            /* accept = grant: no request lost to a refresh */
	assign mem_valid = sd_ack;
	assign mem_rdata = sd_dat;

	player_sdram #(
		.INIT_CLOCKS(INIT_CLOCKS), .REFRESH_CLOCKS(REFRESH_CLOCKS),
		.RD_DELAY(RD_DELAY)
	) sdram (
		.clk(clk), .reset(reset), .ready(sd_ready),
		.wb_cyc(mem_req), .wb_stb(mem_req), .wb_we(sd_we), .wb_sel(sd_sel),
		.wb_adr(sd_adr), .wb_cti(sd_cti), .wb_dat_i(sd_wdat), .wb_dat_o(sd_dat),
		.wb_ack(sd_ack), .wb_accept(sd_accept),
		.sdr_a(sdr_a), .sdr_ba(sdr_ba), .sdr_dq_i(sdr_dq_i), .sdr_dq_o(sdr_dq_o),
		.sdr_dq_oe_n(sdr_dq_oe_n), .sdr_dqm(sdr_dqm),
		.sdr_ras_n(sdr_ras_n), .sdr_cas_n(sdr_cas_n), .sdr_we_n(sdr_we_n)
	);

	sdram_model #(.AW(16)) mem (
		.clk(clk), .a(sdr_a), .ba(sdr_ba), .dqm(sdr_dqm),
		.ras_n(sdr_ras_n), .cas_n(sdr_cas_n), .we_n(sdr_we_n),
		.dq_i(sdr_dq_o), .dq_o(sdr_dq_i),
		.rd_count(rd_count), .wr_count(wr_count), .row_errors(row_errors),
		.init_we(init_we), .init_addr(init_addr), .init_data(init_data)
	);
endmodule
