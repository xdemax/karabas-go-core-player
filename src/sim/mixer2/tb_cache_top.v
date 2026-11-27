`timescale 1ns / 1ps
`default_nettype none
/*
 tb_cache_top.v - the line cache and the SDRAM arbiter wired together for
 tb_cache.cpp. The cache fills through the audio master; the CPU master and the
 SDRAM model are driven from C++.

 aud_ext selects the audio master: 0 - the cache's fill port, 1 - the external
 requester used by the starvation test (the cache is then cut off from the bus).
*/
module tb_cache_top #(
	parameter FILL_TIMEOUT = 64,
	parameter WATCHDOG_CLOCKS = 64
) (
	input  wire clk,
	input  wire reset,

	/* cache engine port */
	input  wire req,
	input  wire [4:0] voice,
	input  wire [23:0] addr,
	input  wire bwd,
	input  wire [23:0] smp_len,
	input  wire [23:0] loop_s,
	input  wire [23:0] loop_e,
	output wire [15:0] data,
	output wire valid,

	/* cache second port */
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

	/* CPU master */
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
	output wire cpu_timeout,

	/* external audio requester */
	input  wire aud_ext,
	input  wire cut_cache,         // test hook: hide the audio grant/data from the cache
	input  wire ext_req,
	input  wire [22:0] ext_addr,
	output wire aud_grant,
	output wire aud_rvalid,
	output wire [31:0] aud_rdata,
	output wire aud_timeout,
	output wire busy,

	/* SDRAM model */
	output wire mem_req,
	output wire mem_we,
	output wire [22:0] mem_addr,
	output wire [31:0] mem_wdata,
	output wire [3:0] mem_sel,
	output wire mem_burst,
	output wire [2:0] mem_cti,
	input  wire mem_grant,
	input  wire mem_valid,
	input  wire [31:0] mem_rdata
);
	wire c_mem_req;
	wire [22:0] c_mem_addr;
	wire c_mem_grant, c_mem_valid;
	wire [31:0] c_mem_data;

	wire aud_req_m = aud_ext ? ext_req : c_mem_req;
	wire [22:0] aud_addr_m = aud_ext ? ext_addr : c_mem_addr;
	wire aud_grant_m, aud_rvalid_m;
	wire [31:0] aud_rdata_m;

	/* the cache only sees its grant/data while it owns the audio master */
	assign c_mem_grant = aud_grant_m && !aud_ext && !cut_cache;
	assign c_mem_valid = aud_rvalid_m && !aud_ext && !cut_cache;
	assign c_mem_data  = aud_rdata_m;

	assign aud_grant = aud_grant_m;
	assign aud_rvalid = aud_rvalid_m;
	assign aud_rdata = aud_rdata_m;

	mixer_line_cache #(
		.VOICES(32), .VOICE_AW(5), .AW(24), .PREFETCH_AHEAD(8),
		.FILL_TIMEOUT(FILL_TIMEOUT)
	) cache (
		.clk(clk), .reset(reset),
		.req(req), .voice(voice), .addr(addr), .bwd(bwd),
		.smp_len(smp_len), .loop_s(loop_s), .loop_e(loop_e),
		.data(data), .valid(valid),
		.mem_req(c_mem_req), .mem_addr(c_mem_addr), .mem_grant(c_mem_grant),
		.mem_valid(c_mem_valid), .mem_data(c_mem_data),
		.fill_timeout(fill_timeout),
		.ld_we(ld_we), .ld_voice(ld_voice), .ld_slot(ld_slot), .ld_word(ld_word),
		.ld_wdata(ld_wdata), .ld_tag_we(ld_tag_we), .ld_tag(ld_tag),
		.ld_valid(ld_valid), .ld_ready(ld_ready),
		.clr_stats(clr_stats), .miss_count(miss_count)
	);

	mixer_sdram_arbiter #(
		.ADDR_W(23), .BURST(8), .CPU_MAX_STALL(32),
		.WATCHDOG_CLOCKS(WATCHDOG_CLOCKS)
	) arb (
		.clk(clk), .reset(reset),
		.cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_burst(cpu_burst),
		.cpu_addr(cpu_addr), .cpu_wdata(cpu_wdata), .cpu_sel(cpu_sel),
		.cpu_grant(cpu_grant), .cpu_rdata(cpu_rdata), .cpu_rvalid(cpu_rvalid),
		.cpu_reject(cpu_reject), .cpu_timeout(cpu_timeout),
		.aud_req(aud_req_m), .aud_addr(aud_addr_m),
		.aud_grant(aud_grant_m), .aud_rdata(aud_rdata_m), .aud_rvalid(aud_rvalid_m),
		.aud_timeout(aud_timeout),
		.mem_req(mem_req), .mem_we(mem_we), .mem_addr(mem_addr),
		.mem_wdata(mem_wdata), .mem_sel(mem_sel), .mem_burst(mem_burst),
		.mem_cti(mem_cti), .mem_grant(mem_grant),
		.mem_valid(mem_valid), .mem_rdata(mem_rdata), .busy(busy)
	);
endmodule
