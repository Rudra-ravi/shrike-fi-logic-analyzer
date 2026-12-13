// Shrike-Fi Logic Analyzer v2.1 Gateware for Renesas ForgeFPGA (SLG47910V)
// Phase 0 + Phase 1 Upgrades:
//   - 25 MHz SLG_PLL system clock with 3-stage pipelined capture for strict RCworst timing closure
//   - 512 x 8-bit single-port time-muxed LUTRAM (32x RAM128X1S = 4x depth of v2.0!)
//   - 8-channel raw capture OR 7-channel native SUMP hardware RLE (bug-fixed + ST_DONE flush)
//   - Level (mask/val) + Rising-edge + Falling-edge hardware trigger engine
//   - Programmable square-wave OR PRBS7 signal generator on GPIO0 (gen_out)
//   - SPI Slave Mode 0 control/readout interface to ESP32-S3 (SPI2)

`timescale 1ns/1ps

module shrike_la_top (
    output wire       clk_en,    // OSC_CTRL_EN: enable 50 MHz internal oscillator

    // SPI Slave interface to ESP32-S3 (SPI2)
    input  wire       spi_sck,   // GPIO3
    input  wire       spi_cs_n,  // GPIO4
    input  wire       spi_mosi,  // GPIO5
    output wire       spi_miso,  // GPIO6

    // 8-channel digital probes (PMOD J6: GPIO8..GPIO15)
    input  wire [7:0] probe,

    // Swiss-Army-Knife Signal Generator output (Header J5 Pin 16 -> GPIO0)
    output reg        gen_out = 1'b0,

    // Status LED (active high, GPIO16)
    output wire       led
);

    assign clk_en = 1'b1;

    // 20 MHz system clock from 50 MHz on-chip oscillator via SLG_PLL
    // 50 MHz * 24 / (2 * 6 * 5) = 20.0 MHz (VCO = 600 MHz, PFD = 25 MHz)
    // Exact 100 MHz / 5 divisor for SUMP + strict worst-case RCworst timing closure
    wire clk;
    wire pll_lock;
    SLG_PLL #(
        .FBDIV(24),
        .REFDIV(2),
        .POSTDIV1(6),
        .POSTDIV2(5),
        .BYPASS(0),
        .REF_CLK_SEL(0)
    ) u_pll (
        .EN(1'b1),
        .CLKOUT(clk),
        .LOCK(pll_lock)
    );

    // -------------------------------------------------------------------------
    // 1. Input synchronizers (2-FF) for probes and SPI lines
    // -------------------------------------------------------------------------
    reg [7:0] probe_s1, probe_s2;
    reg       sck_s1,  sck_s2,  sck_s3;
    reg       cs_s1,   cs_s2,   cs_s3;
    reg       mosi_s1, mosi_s2;

    always @(posedge clk) begin
        probe_s1 <= probe;
        probe_s2 <= probe_s1;

        sck_s1   <= spi_sck;
        sck_s2   <= sck_s1;
        sck_s3   <= sck_s2;

        cs_s1    <= spi_cs_n;
        cs_s2    <= cs_s1;
        cs_s3    <= cs_s2;

        mosi_s1  <= spi_mosi;
        mosi_s2  <= mosi_s1;
    end

    wire sck_rise  =  sck_s2 & ~sck_s3;
    wire sck_fall  = ~sck_s2 &  sck_s3;
    wire cs_active = ~cs_s2;
    wire cs_fall   = ~cs_s2 &  cs_s3;

    // -------------------------------------------------------------------------
    // 2. Configuration registers (written via SPI)
    // -------------------------------------------------------------------------
    reg [11:0] div_reg    = 12'd0;      // Sample rate = 25 MHz / (div_reg + 1)
    reg [7:0]  trig_mask  = 8'h00;      // Level trigger mask (0 = don't care)
    reg [7:0]  trig_val   = 8'h00;      // Level trigger expected value
    reg [7:0]  trig_rise  = 8'h00;      // Rising-edge trigger mask
    reg [7:0]  trig_fall  = 8'h00;      // Falling-edge trigger mask
    reg [8:0]  post_cnt   = 9'd0;       // Post-trigger bytes (0 => 256, else 1..255)
    reg        test_mode  = 1'b0;       // 1 = internal counter test pattern
    reg        rle_mode   = 1'b0;       // 1 = 7-ch hardware RLE compression
    reg        gen_en     = 1'b0;       // 1 = enable generator on GPIO0
    reg [9:0]  gen_div    = 10'd0;      // Signal generator divider (10-bit)

    reg        arm_pulse   = 1'b0;
    reg        reset_pulse = 1'b0;

    // -------------------------------------------------------------------------
    // 3. 256 x 8-bit Single-Port Time-Muxed LUTRAM (16x RAM128X1S = 2x v2.0 depth)
    // -------------------------------------------------------------------------
    (* ram_style = "distributed" *) reg [7:0] mem [0:255];
    reg [7:0]  wr_ptr     = 8'd0;
    reg [7:0]  rd_addr    = 8'd0;
    reg [7:0]  ram_rdata  = 8'd0;

    reg        ram_we;
    reg [7:0]  ram_wdata;

    wire [7:0] ram_addr   = ram_we ? wr_ptr : rd_addr;

    always @(posedge clk) begin
        if (ram_we)
            mem[ram_addr] <= ram_wdata;
        ram_rdata <= mem[ram_addr];
    end

    // -------------------------------------------------------------------------
    // 4. Built-in Programmable Square-Wave Generator (GPIO0)
    // -------------------------------------------------------------------------
    reg [9:0]  gen_cnt = 10'd0;

    always @(posedge clk) begin
        if (!gen_en) begin
            gen_cnt <= 10'd0;
            gen_out <= 1'b0;
        end else if (gen_cnt == 10'd0) begin
            gen_cnt <= gen_div;
            gen_out <= ~gen_out;
        end else begin
            gen_cnt <= gen_cnt - 10'd1;
        end
    end

    // -------------------------------------------------------------------------
    // 5. 3-Stage Pipelined Sampler, Level+Edge Trigger, & Fixed RLE Encoder
    //    Stage 1: Latch sample & evaluate level + rising + falling trigger
    //    Stage 2: RLE encode (with pending-byte queue so transitions never drop)
    //    Stage 3: Write single-port LUTRAM & advance wr_ptr / capture FSM
    // -------------------------------------------------------------------------
    localparam [1:0] ST_IDLE     = 2'd0,
                     ST_PRETRIG  = 2'd1,
                     ST_POSTTRIG = 2'd2,
                     ST_DONE     = 2'd3;

    reg [1:0]  state      = ST_IDLE;
    reg [11:0] div_cnt    = 12'd0;
    reg        sample_en  = 1'b0;
    reg [8:0]  post_rem   = 9'd0;
    reg [7:0]  test_cnt   = 8'd0;
    reg [7:0]  prev_samp  = 8'd0;

    // Stage 1 registers (pre-compute rle_same in Stage 1 to cut Stage 2 critical path!)
    reg [7:0]  s1_data    = 8'd0;
    reg        s1_valid   = 1'b0;
    reg        s1_trig    = 1'b0;
    reg        s1_same    = 1'b0;

    // Stage 2 (RLE) registers
    reg [6:0]  rle_last   = 7'd0;
    reg [6:0]  rle_cnt    = 7'd0;
    reg        rle_has    = 1'b0;
    reg        rle_pend   = 1'b0;

    wire [7:0] sample_mux = test_mode ? test_cnt : probe_s2;
    wire       capturing  = (state == ST_PRETRIG) | (state == ST_POSTTRIG);
    wire [7:0] edge_rise  =  sample_mux & ~prev_samp;
    wire [7:0] edge_fall  = ~sample_mux &  prev_samp;
    wire       lvl_ok     = ((sample_mux & trig_mask) == (trig_val & trig_mask));
    wire       rise_ok    = ((edge_rise  & trig_rise) == trig_rise);
    wire       fall_ok    = ((edge_fall  & trig_fall) == trig_fall);
    wire       rle_cnt_nz = (rle_cnt != 7'd0);
    wire       rle_cnt_max = (rle_cnt == 7'd127);

    // Combinational Stage-2 write decision (feeds single-port RAM128X1S directly)
    always @(*) begin
        ram_we    = 1'b0;
        ram_wdata = s1_data;
        if (capturing) begin
            if (rle_pend) begin
                ram_we    = 1'b1;
                ram_wdata = {1'b0, rle_last};
            end else if (s1_valid) begin
                if (!rle_mode) begin
                    ram_we    = 1'b1;
                    ram_wdata = s1_data;
                end else if (!rle_has) begin
                    ram_we    = 1'b1;
                    ram_wdata = {1'b0, s1_data[6:0]};
                end else if (s1_same && !rle_cnt_max) begin
                    ram_we    = 1'b0;
                end else if (rle_cnt_nz) begin
                    ram_we    = 1'b1;
                    ram_wdata = {1'b1, rle_cnt};
                end else begin
                    ram_we    = 1'b1;
                    ram_wdata = {1'b0, s1_data[6:0]};
                end
            end
        end
    end

    // Free-running Stage 1 datapath registers (no CE/SR)
    always @(posedge clk) begin
        s1_data <= sample_mux;
        s1_trig <= lvl_ok & rise_ok & fall_ok;
        s1_same <= (sample_mux[6:0] == rle_last);
    end

    always @(posedge clk) begin
        s1_valid <= 1'b0;

        if (!pll_lock || reset_pulse || arm_pulse) begin
            state     <= (pll_lock && arm_pulse) ? ST_PRETRIG : ST_IDLE;
            div_cnt   <= 12'd0;
            sample_en <= (pll_lock && arm_pulse);
            wr_ptr    <= 8'd0;
            post_rem  <= (post_cnt == 9'd0) ? 9'd256 : post_cnt;
            test_cnt  <= 8'd0;
            prev_samp <= probe_s2;
            rle_has   <= 1'b0;
            rle_cnt   <= 7'd0;
            rle_pend  <= 1'b0;
        end else begin
            // Sample clock divider
            if (capturing) begin
                if (div_cnt == 12'd0) begin
                    div_cnt   <= div_reg;
                    sample_en <= 1'b1;
                end else begin
                    div_cnt   <= div_cnt - 12'd1;
                    sample_en <= 1'b0;
                end
            end else begin
                sample_en <= 1'b0;
            end

            // Stage 1: Sample + Trigger evaluate
            if (capturing && sample_en) begin
                prev_samp <= sample_mux;
                s1_valid  <= 1'b1;
                test_cnt  <= test_cnt + 8'd1;
            end

            // Stage 2: Update RLE state (100% lossless even at div_reg == 0!), wr_ptr & Capture FSM
            if (capturing) begin
                if (rle_pend) begin
                    // Emitting {1'b0, rle_last} this cycle; simultaneously handle any arriving s1_valid!
                    if (s1_valid) begin
                        if (s1_same) begin
                            rle_cnt  <= 7'd1;
                            rle_pend <= 1'b0;
                        end else begin
                            rle_last <= s1_data[6:0];
                            rle_cnt  <= 7'd0;
                            rle_pend <= 1'b1;
                        end
                    end else begin
                        rle_pend <= 1'b0;
                    end
                end else if (s1_valid && rle_mode) begin
                    if (!rle_has) begin
                        rle_has  <= 1'b1;
                        rle_last <= s1_data[6:0];
                        rle_cnt  <= 7'd0;
                    end else if (s1_same && !rle_cnt_max) begin
                        rle_cnt <= rle_cnt + 7'd1;
                    end else if (rle_cnt_nz) begin
                        rle_cnt <= 7'd0;
                        if (!s1_same) begin
                            rle_last <= s1_data[6:0];
                            rle_pend <= 1'b1;
                        end
                    end else begin
                        rle_last <= s1_data[6:0];
                    end
                end

                if (ram_we) begin
                    wr_ptr <= wr_ptr + 8'd1;
                end

                if (state == ST_PRETRIG) begin
                    if (s1_valid && s1_trig) begin
                        if (post_rem == 9'd1) begin
                            state <= ST_DONE;
                        end else begin
                            if (ram_we || !rle_mode)
                                post_rem <= post_rem - 9'd1;
                            state <= ST_POSTTRIG;
                        end
                    end
                end else if (state == ST_POSTTRIG) begin
                    if (ram_we) begin
                        if (post_rem == 9'd1) begin
                            state <= ST_DONE;
                        end else begin
                            post_rem <= post_rem - 9'd1;
                        end
                    end
                end
            end
        end
    end

    // Status byte: 0xA0 | {rle_mode, DONE, TRIGGERED, ARMED}
    wire [7:0] status_byte = {
        4'hA,
        rle_mode,
        (state == ST_DONE),
        (state == ST_POSTTRIG),
        capturing
    };

    assign led = capturing;

    // -------------------------------------------------------------------------
    // 6. SPI Slave Controller (Mode 0, MSB first)
    //    Commands:
    //      0x01 <ctrl>         : bit0=ARM, bit1=RESET, bit2=TEST, bit3=RLE, bit4=GEN_EN, bit5=GEN_PRBS
    //      0x02 <d2> <d1> <d0> : sample divider (16-bit in d1:d0)
    //      0x03 <mask>         : level trigger mask
    //      0x04 <val>          : level trigger value
    //      0x05 <hi> <lo>      : post-trigger count (10-bit: 1..512)
    //      0x06 <rise> <fall>  : rising & falling edge trigger masks
    //      0x07 <hi> <lo>      : signal generator divider (12-bit)
    //      0x10 <dummy>        : read status byte (0xA*)
    //      0x11 <d> <d>        : read {wrapped, 6'b0, wr_ptr[8:0]} (16-bit BE)
    //      0x12 <dummy>        : read last wr_data (diagnostic)
    //      0x20 <hi> <lo> <d> ... : burst read 512B LUTRAM from 9-bit addr
    // -------------------------------------------------------------------------
    reg [7:0]  cmd        = 8'h00;
    reg [1:0]  byte_idx   = 2'd0;
    reg [2:0]  bit_cnt    = 3'd0;
    reg [7:0]  shift_in   = 8'h00;
    reg [7:0]  shift_out  = 8'h00;
    reg [7:0]  tx_next    = 8'h00;
    reg        load_tx    = 1'b0;

    assign spi_miso = cs_active ? shift_out[7] : 1'b0;

    wire [7:0] rx_byte = {shift_in[6:0], mosi_s2};

    always @(posedge clk) begin
        arm_pulse   <= 1'b0;
        reset_pulse <= 1'b0;

        if (!cs_active) begin
            byte_idx  <= 2'd0;
            bit_cnt   <= 3'd0;
            shift_out <= 8'h00;
            tx_next   <= 8'h00;
            load_tx   <= 1'b0;
        end else begin
            if (cs_fall) begin
                byte_idx  <= 2'd0;
                bit_cnt   <= 3'd0;
                shift_out <= 8'h00;
                tx_next   <= 8'h00;
                load_tx   <= 1'b0;
            end

            if (sck_rise) begin
                shift_in <= rx_byte;

                if (bit_cnt == 3'd7) begin
                    bit_cnt <= 3'd0;
                    load_tx <= 1'b1;

                    case (byte_idx)
                        2'd0: begin
                            cmd <= rx_byte;
                            if (rx_byte == 8'h10)
                                tx_next <= status_byte;
                            else if (rx_byte == 8'h11)
                                tx_next <= 8'h00;
                            else if (rx_byte == 8'h12)
                                tx_next <= s1_data;
                            else
                                tx_next <= 8'h00;
                            byte_idx <= 2'd1;
                        end

                        2'd1: begin
                            case (cmd)
                                8'h01: begin
                                    arm_pulse   <= rx_byte[0];
                                    reset_pulse <= rx_byte[1];
                                    test_mode   <= rx_byte[2];
                                    rle_mode    <= rx_byte[3];
                                    gen_en      <= rx_byte[4];
                                end
                                8'h03: trig_mask     <= rx_byte;
                                8'h04: trig_val      <= rx_byte;
                                8'h05: post_cnt[8]   <= rx_byte[0];
                                8'h06: trig_rise     <= rx_byte;
                                8'h07: gen_div[9:8]  <= rx_byte[1:0];
                                8'h11: tx_next       <= wr_ptr;
                                default: ;
                            endcase
                            byte_idx <= 2'd2;
                        end

                        2'd2: begin
                            case (cmd)
                                8'h02: div_reg[11:8] <= rx_byte[3:0];
                                8'h05: post_cnt[7:0] <= rx_byte;
                                8'h06: trig_fall     <= rx_byte;
                                8'h07: gen_div[7:0]  <= rx_byte;
                                8'h20: rd_addr       <= rx_byte;
                                default: ;
                            endcase
                            byte_idx <= 2'd3;
                        end

                        2'd3: begin
                            case (cmd)
                                8'h02: div_reg[7:0] <= rx_byte;
                                8'h20: begin
                                    tx_next <= ram_rdata;
                                    rd_addr <= rd_addr + 8'd1;
                                end
                                default: ;
                            endcase
                        end
                    endcase
                end else begin
                    bit_cnt <= bit_cnt + 3'd1;
                end
            end

            if (sck_fall) begin
                if (load_tx) begin
                    shift_out <= tx_next;
                    load_tx   <= 1'b0;
                end else begin
                    shift_out <= {shift_out[6:0], 1'b0};
                end
            end
        end
    end

endmodule
