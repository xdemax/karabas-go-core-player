`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_sdram_arbiter.v - two-master SDRAM arbiter of the TDM mixer (M3a).

 Masters: the CPU (one word or a 16-word burst, reads and writes) and the audio line
 cache (16-word read bursts). The audio master has priority, but the CPU is not
 starved: it wins as soon as it has waited CPU_MAX_STALL - (BURST + 4) clocks, and no
 new audio burst is started while that would push its wait past CPU_MAX_STALL. A
 burst already in flight is never preempted, so the actual wait is bounded by
 CPU_MAX_STALL + (one burst + memory latency).

 Handshake, the same on every port (req/grant/valid):
   req + addr       held until grant (the master may drop req after the grant)
   grant            one clock, the request is accepted at this edge
   rvalid + rdata   one pulse per returned word; for a write rvalid is the ack
 A burst is BURST words; the master counts the rvalid pulses.

 Memory side: mem_req/mem_grant start a transaction, mem_valid returns one word per
 clock (for a write it is the write acknowledge). The audio path is read-only.
*/
module mixer_sdram_arbiter #(
	parameter ADDR_W = 23,           // word address (32-bit words)
	parameter BURST = 16,
	parameter CPU_MAX_STALL = 32
) (
	input  wire clk,
	input  wire reset,

	/* CPU master */
	input  wire cpu_req,
	input  wire cpu_we,
	input  wire cpu_burst,
	input  wire [ADDR_W-1:0] cpu_addr,
	input  wire [31:0] cpu_wdata,
	output reg  cpu_grant,
	output reg  [31:0] cpu_rdata,
	output reg  cpu_rvalid,

	/* audio master (read bursts) */
	input  wire aud_req,
	input  wire [ADDR_W-1:0] aud_addr,
	output reg  aud_grant,
	output reg  [31:0] aud_rdata,
	output reg  aud_rvalid,

	/* memory controller */
	output reg  mem_req,
	output reg  mem_we,
	output reg  [ADDR_W-1:0] mem_addr,
	output reg  [31:0] mem_wdata,
	output reg  mem_burst,
	input  wire mem_grant,
	input  wire mem_valid,
	input  wire [31:0] mem_rdata,

	output wire busy
);
	localparam [1:0] A_IDLE = 2'd0, A_ISSUE = 2'd1, A_DATA = 2'd2;

	reg [1:0] ast;
	reg sel_cpu;                     // 1 = the current transaction belongs to the CPU
	reg [4:0] len;                   // words of this transaction
	reg [4:0] beat;
	reg [15:0] cpu_wait;             // clocks the CPU request has been pending
	reg cpu_force;                   // the CPU has waited long enough, it must win

	assign busy = (ast != A_IDLE);

	/* a new audio burst costs about BURST clocks plus the memory latency; start one
	   only if the CPU still has that much slack (four extra clocks for the grant) */
	wire cpu_urgent = cpu_force ||
	                  (cpu_req && ((cpu_wait + (BURST + 4)) >= CPU_MAX_STALL));

	always @(posedge clk) begin
		if (reset) begin
			ast <= A_IDLE;
			sel_cpu <= 1'b0;
			len <= 5'd1;
			beat <= 5'd0;
			cpu_wait <= 16'd0;
			cpu_force <= 1'b0;
			mem_req <= 1'b0;
			mem_we <= 1'b0;
			mem_addr <= 0;
			mem_wdata <= 32'd0;
			mem_burst <= 1'b0;
			cpu_grant <= 1'b0;
			cpu_rvalid <= 1'b0;
			cpu_rdata <= 32'd0;
			aud_grant <= 1'b0;
			aud_rvalid <= 1'b0;
			aud_rdata <= 32'd0;
		end else begin
			cpu_grant <= 1'b0;
			cpu_rvalid <= 1'b0;
			aud_grant <= 1'b0;
			aud_rvalid <= 1'b0;

			/* fairness: count the wait, force the CPU when it runs out of slack */
			if (cpu_grant || !cpu_req) begin
				cpu_wait <= 16'd0;
				cpu_force <= 1'b0;
			end else begin
				if (cpu_wait != 16'hFFFF) cpu_wait <= cpu_wait + 1'b1;
				if (!cpu_force && ((cpu_wait + 1'b1) >= CPU_MAX_STALL))
					cpu_force <= 1'b1;
			end

			case (ast)
				A_IDLE: begin
					if (aud_req && !cpu_urgent) begin
						sel_cpu <= 1'b0;
						len <= BURST;
						mem_addr <= aud_addr;
						mem_we <= 1'b0;
						mem_wdata <= 32'd0;
						mem_burst <= 1'b1;
						mem_req <= 1'b1;
						aud_grant <= 1'b1;
						ast <= A_ISSUE;
					end else if (cpu_req) begin
						sel_cpu <= 1'b1;
						len <= (cpu_we || !cpu_burst) ? 5'd1 : BURST;
						mem_addr <= cpu_addr;
						mem_we <= cpu_we;
						mem_wdata <= cpu_wdata;
						mem_burst <= cpu_we ? 1'b0 : cpu_burst;
						mem_req <= 1'b1;
						cpu_grant <= 1'b1;
						ast <= A_ISSUE;
					end
				end

				A_ISSUE: if (mem_grant) begin
					mem_req <= 1'b0;
					beat <= 5'd0;
					ast <= A_DATA;
				end

				A_DATA: if (mem_valid) begin
					if (sel_cpu) begin
						cpu_rdata <= mem_rdata;
						cpu_rvalid <= 1'b1;
					end else begin
						aud_rdata <= mem_rdata;
						aud_rvalid <= 1'b1;
					end
					if (beat == (len - 5'd1)) begin
						mem_req <= 1'b0;
						ast <= A_IDLE;
					end else
						beat <= beat + 5'd1;
				end

				default: ast <= A_IDLE;
			endcase
		end
	end
endmodule
