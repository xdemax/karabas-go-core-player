`timescale 1ns / 1ps
`default_nettype none
/*
 mixer_line_cache.v - two-line sample cache of the TDM mixer (M3a).

 32 voices x 2 lines x 32 samples x 16 bit = 4 KB (2 RAMB16). A line is 32 samples
 = 16 words of 32 bit, i.e. exactly one SDRAM burst of 16x32. The line number is
 addr >> 5: the slot is addr[5], the tag is addr[AW-1:6] (the upper bits of the
 address), plus a valid bit.

 Read port: one 16-bit sample per request, one clock of latency. A miss returns the
 last sample that hit for that voice (hold-last, no silence and no click) and clears
 valid; miss_count counts those requests until clr_stats.

 Prefetch: when a read is within PREFETCH_AHEAD samples of the end of its line (or of
 the start, when bwd=1) and the neighbouring line is absent, its burst is queued. One
 burst is in flight at a time, one more request waits in the pending slot; a demand
 miss replaces a queued prefetch, so a jump is repaired before a look-ahead.

 The second port writes 32-bit words and tags directly: it loads the cache before the
 SDRAM path exists and serves the tests. It is idle while a fill runs; the fill wins.

 In the default configuration addr is a 24-bit sample address, so mem_addr is a
 23-bit word address of the 32 MB SDRAM; a burst never crosses an SDRAM row because
 the line (64 B) fits between the row boundaries used by player_sdram (a[9:2]).
*/
module mixer_line_cache #(
	parameter VOICES = 32,
	parameter VOICE_AW = 5,          // VOICES must be 1 << VOICE_AW
	parameter AW = 24,               // sample address bits (16-bit samples)
	parameter PREFETCH_AHEAD = 12    // samples of runway before a line boundary
) (
	input  wire clk,
	input  wire reset,

	/* engine read port: req, voice, addr -> data, valid one clock later */
	input  wire req,
	input  wire [VOICE_AW-1:0] voice,
	input  wire [AW-1:0] addr,
	input  wire bwd,                 // the address walks backwards: prefetch the previous line
	output wire [15:0] data,
	output wire valid,               // 1 = hit; 0 = miss, data holds the last valid sample

	/* SDRAM fill port: one 16x32 burst per line, word address */
	output reg  mem_req,
	output reg  [AW-2:0] mem_addr,
	input  wire mem_grant,
	input  wire mem_valid,
	input  wire [31:0] mem_data,

	/* second port: load/test */
	input  wire ld_we,
	input  wire [VOICE_AW-1:0] ld_voice,
	input  wire ld_slot,
	input  wire [3:0] ld_word,
	input  wire [31:0] ld_wdata,
	input  wire ld_tag_we,
	input  wire [AW-7:0] ld_tag,
	input  wire ld_valid,

	input  wire clr_stats,
	output reg  [15:0] miss_count
);
	localparam TAG_W = AW - 6;

	// ---- line and tag storage ----------------------------------------------
	/* {voice, slot, word[3:0]}, 16 words of two samples per line */
	reg [31:0] line_ram [0:(VOICES*32)-1];
	/* tag per voice and slot, read asynchronously for the tag compare; the tag
	   bits carry no reset, only the valid bits do, so this stays LUTRAM */
	reg [TAG_W-1:0] tag_ram [0:(VOICES*2)-1];
	reg [(VOICES*2)-1:0] tag_valid;

	reg [31:0] ram_rdata;

	wire [VOICE_AW+4:0] raddr = {voice, addr[5], addr[4:1]};
	wire [AW-7:0] req_tag = addr[AW-1:6];
	wire [TAG_W-1:0] tag_q = tag_ram[{voice, addr[5]}];
	wire hit = tag_valid[{voice, addr[5]}] && (tag_q == req_tag);

	// ---- read pipeline: one clock ------------------------------------------
	reg r_hit;
	reg r_half;
	reg [VOICE_AW-1:0] r_voice;
	reg [15:0] hold_ram [0:VOICES-1];

	wire [15:0] hit_sample = r_half ? ram_rdata[31:16] : ram_rdata[15:0];

	assign data  = r_hit ? hit_sample : hold_ram[r_voice];
	assign valid = r_hit;

	integer i;
	always @(posedge clk) begin
		if (reset) begin
			r_hit <= 1'b0;
			r_half <= 1'b0;
			r_voice <= 0;
			ram_rdata <= 32'd0;
			for (i = 0; i < VOICES; i = i + 1) hold_ram[i] <= 16'd0;
		end else begin
			r_hit <= req && hit;
			r_half <= addr[0];
			r_voice <= voice;
			ram_rdata <= line_ram[raddr];
			if (r_hit) hold_ram[r_voice] <= hit_sample;
		end
	end

	// ---- prefetch decision -------------------------------------------------
	wire [4:0] ofs = addr[4:0];
	wire [AW-1:0] nb_addr = bwd ? (addr - 8'd32) : (addr + 8'd32);
	wire nb_ok = !(bwd && (addr < 32));
	wire [AW-7:0] nb_tag = nb_addr[AW-1:6];
	wire [TAG_W-1:0] nb_q = tag_ram[{voice, nb_addr[5]}];
	wire nb_present = tag_valid[{voice, nb_addr[5]}] && (nb_q == nb_tag);
	wire nb_ofs_ok = bwd ? (ofs < PREFETCH_AHEAD) : (ofs >= (32 - PREFETCH_AHEAD));
	wire prefetch = req && hit && nb_ok && nb_ofs_ok && !nb_present;

	wire req_slot = addr[5];

	// ---- fill engine: one burst of 16 words in flight, one pending slot ----
	localparam [1:0] F_IDLE = 2'd0, F_REQ = 2'd1, F_DATA = 2'd2;

	reg [1:0] fst;
	reg p_valid;
	reg p_demand;
	reg [VOICE_AW-1:0] p_voice;
	reg p_slot;
	reg [TAG_W-1:0] p_tag;

	reg [VOICE_AW-1:0] f_voice;
	reg f_slot;
	reg [TAG_W-1:0] f_tag;
	reg [3:0] f_word;

	wire popped = (fst == F_IDLE) && p_valid;

	wire cur_is_req = (fst != F_IDLE) && (f_voice == voice) &&
	                  (f_slot == req_slot) && (f_tag == req_tag);
	wire pend_is_req = p_valid && (p_voice == voice) &&
	                   (p_slot == req_slot) && (p_tag == req_tag);
	wire cur_is_nb = (fst != F_IDLE) && (f_voice == voice) &&
	                 (f_slot == nb_addr[5]) && (f_tag == nb_tag);
	wire pend_is_nb = p_valid && (p_voice == voice) &&
	                  (p_slot == nb_addr[5]) && (p_tag == nb_tag);

	always @(posedge clk) begin
		if (reset) begin
			fst <= F_IDLE;
			mem_req <= 1'b0;
			mem_addr <= 0;
			p_valid <= 1'b0;
			p_demand <= 1'b0;
			p_voice <= 0;
			p_slot <= 1'b0;
			p_tag <= 0;
			f_voice <= 0;
			f_slot <= 1'b0;
			f_tag <= 0;
			f_word <= 4'd0;
			miss_count <= 16'd0;
			tag_valid <= 0;
		end else begin
			case (fst)
				F_IDLE: if (p_valid) begin
					f_voice <= p_voice;
					f_slot <= p_slot;
					f_tag <= p_tag;
					f_word <= 4'd0;
					mem_addr <= {p_tag, p_slot, 4'b0000};
					mem_req <= 1'b1;
					p_valid <= 1'b0;
					fst <= F_REQ;
				end

				F_REQ: if (mem_grant) begin
					mem_req <= 1'b0;
					f_word <= 4'd0;
					fst <= F_DATA;
				end

				F_DATA: if (mem_valid) begin
					if (f_word == 4'd15)
						fst <= F_IDLE;
					else
						f_word <= f_word + 4'd1;
				end

				default: fst <= F_IDLE;
			endcase

			/* one write port: the fill owns it from the request to the last word */
			if (fst == F_DATA && mem_valid)
				line_ram[{f_voice, f_slot, f_word}] <= mem_data;
			else if (ld_we && fst == F_IDLE)
				line_ram[{ld_voice, ld_slot, ld_word}] <= ld_wdata;

			/* tag/valid: written when the last word of the burst lands */
			if (ld_tag_we && fst == F_IDLE) begin
				tag_ram[{ld_voice, ld_slot}] <= ld_tag;
				tag_valid[{ld_voice, ld_slot}] <= ld_valid;
			end
			if (fst == F_DATA && mem_valid && f_word == 4'd15) begin
				tag_ram[{f_voice, f_slot}] <= f_tag;
				tag_valid[{f_voice, f_slot}] <= 1'b1;
			end

			/* enqueue: a demand miss outranks a prefetch; the slot is free when
			   the engine pops it in this same cycle (the case above captured it) */
			if (req) begin
				if (!hit) begin
					if (!cur_is_req) begin
						if (pend_is_req) begin
							if (!p_demand) p_demand <= 1'b1;
						end else if (!p_valid || popped) begin
							p_valid <= 1'b1;
							p_demand <= 1'b1;
							p_voice <= voice;
							p_slot <= req_slot;
							p_tag <= req_tag;
						end else if (!p_demand) begin
							/* a demand replaces a queued prefetch of another line */
							p_demand <= 1'b1;
							p_voice <= voice;
							p_slot <= req_slot;
							p_tag <= req_tag;
						end
					end
				end else if (prefetch) begin
					if (!cur_is_nb && !pend_is_nb && (!p_valid || popped)) begin
						p_valid <= 1'b1;
						p_demand <= 1'b0;
						p_voice <= voice;
						p_slot <= nb_addr[5];
						p_tag <= nb_tag;
					end
				end
			end

			if (clr_stats)
				miss_count <= 16'd0;
			else if (req && !hit && miss_count != 16'hFFFF)
				miss_count <= miss_count + 1'b1;
		end
	end
endmodule
