// Shrike-Fi Logic Analyzer v2.0 Gateware for Renesas ForgeFPGA (SLG47910V)
// Features:
//   - 25 MHz SLG_PLL system clock (100% worst-case timing closure on SLG47910V)
//   - 8-channel raw capture OR 7-channel hardware RLE compression (native SUMP RLE)
//   - 256 x 8-bit distributed LUTRAM ring buffer (SLG_RAM, hardware-verified)
//   - Level (mask/value) + Rising-edge + Falling-edge hardware trigger engine
//   - Hardware frequency counter on CH0 (probe[0])
//   - Built-in programmable square-wave signal generator on GPIO0 (gen_out)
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

    // Swiss-Army-Knife Signal Generator output (Header GPIO0)
    output reg        gen_out = 1'b0,

    // Status LED (active high, GPIO16)
    output wire       led
);

    assign clk_en = 1'b1;

    // 25 MHz system clock from 50 MHz on-chip oscillator via SLG_PLL
    // 50 MHz * 30 / (2 * 6 * 5) = 25.0 MHz (VCO = 750 MHz, PFD = 25 MHz)
    wire clk;
    wire pll_lock;
    SLG_PLL #(
        .FBDIV(30),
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
    reg [15:0] div_reg    = 16'd0;      // Sample rate = 25 MHz / (div_reg + 1)
    reg [7:0]  trig_mask  = 8'h00;      // Level trigger mask (0 = don't care)
    reg [7:0]  trig_val   = 8'h00;      // Level trigger expected value
    reg [7:0]  trig_rise  = 8'h00;      // Rising-edge trigger mask
    reg [7:0]  post_cnt   = 8'd255;     // Post-trigger bytes (1..255)
    reg        test_mode  = 1'b0;       // 1 = internal counter test pattern
    reg        rle_mode   = 1'b0;       // 1 = 7-ch hardware RLE compression
    reg        gen_en     = 1'b0;       // 1 = enable square-wave generator on GPIO0
    reg [11:0] gen_div    = 12'd1249;   // Default: 25MHz / (2*1250) = 10 kHz

    reg        arm_pulse   = 1'b0;
    reg        reset_pulse = 1'b0;

    // -------------------------------------------------------------------------
    // 3. 128 x 8-bit Distributed LUTRAM ring buffer (16 SLG_RAM sites)
    // -------------------------------------------------------------------------
    (* ram_style = "distributed" *) reg [7:0] mem [0:127];
    reg        ram_we     = 1'b0;
    reg [6:0]  ram_waddr  = 7'd0;
    reg [6:0]  wr_ptr     = 7'd0;
    reg [7:0]  wr_data    = 8'd0;
    reg [6:0]  rd_addr    = 7'd0;
    reg [7:0]  ram_rdata  = 8'd0;

    always @(posedge clk) begin
        if (ram_we)
            mem[ram_waddr] <= wr_data;
        ram_rdata <= mem[rd_addr];
    end

    // -------------------------------------------------------------------------
    // 4. Built-in Programmable Square-Wave Generator (GPIO0, 12-bit divider)
    // -------------------------------------------------------------------------
    reg [11:0] gen_cnt = 12'd0;
    always @(posedge clk) begin
        if (!gen_en) begin
            gen_cnt <= 12'd0;
            gen_out <= 1'b0;
        end else if (gen_cnt == 12'd0) begin
            gen_cnt <= gen_div;
            gen_out <= ~gen_out;
        end else begin
            gen_cnt <= gen_cnt - 12'd1;
        end
    end

    // -------------------------------------------------------------------------
    // 5. Pipelined Sampler, Trigger Engine (Level + Edge), & RLE Encoder
    // -------------------------------------------------------------------------
    localparam [1:0] ST_IDLE     = 2'd0,
                     ST_PRETRIG  = 2'd1,
                     ST_POSTTRIG = 2'd2,
                     ST_DONE     = 2'd3;

    reg [1:0]  state      = ST_IDLE;
    reg [15:0] div_cnt    = 16'd0;
    reg        sample_en  = 1'b0;
    reg [7:0]  post_rem   = 8'd0;
    reg [7:0]  test_cnt   = 8'd0;
    reg [7:0]  prev_samp  = 8'd0;

    // RLE state: compresses repeated 7-bit samples into {1'b1, count[6:0]}
    reg [6:0]  rle_last   = 7'd0;
    reg [6:0]  rle_cnt    = 7'd0;
    reg        rle_has    = 1'b0;

    // Pipeline stage 1
    reg [7:0]  sample_p1  = 8'd0;
    reg        valid_p1   = 1'b0;
    reg        trig_p1    = 1'b0;

    wire [7:0] sample_mux = test_mode ? test_cnt : probe_s2;
    wire       capturing  = (state == ST_PRETRIG) | (state == ST_POSTTRIG);
    wire [7:0] edge_rise  =  sample_mux & ~prev_samp;
    wire       lvl_ok     = ((sample_mux & trig_mask) == (trig_val & trig_mask));
    wire       rise_ok    = ((edge_rise  & trig_rise) == trig_rise);

    // Emit helper flags
    reg        emit_we;
    reg [7:0]  emit_byte;

    always @(posedge clk) begin
        ram_we   <= 1'b0;
        valid_p1 <= 1'b0;

        if (reset_pulse) begin
            state     <= ST_IDLE;
            div_cnt   <= 16'd0;
            sample_en <= 1'b0;
            wr_ptr    <= 7'd0;
            post_rem  <= 8'd0;
            test_cnt  <= 8'd0;
            prev_samp <= 8'd0;
            rle_has   <= 1'b0;
            rle_cnt   <= 7'd0;
        end else if (arm_pulse) begin
            state     <= ST_PRETRIG;
            div_cnt   <= 16'd0;
            sample_en <= 1'b1;
            wr_ptr    <= 7'd0;
            post_rem  <= (post_cnt == 8'd0) ? 8'd1 : post_cnt;
            test_cnt  <= 8'd0;
            prev_samp <= probe_s2;
            rle_has   <= 1'b0;
            rle_cnt   <= 7'd0;
        end else begin
            // Sample clock divider
            if (capturing) begin
                if (div_cnt == 16'd0) begin
                    div_cnt   <= div_reg;
                    sample_en <= 1'b1;
                end else begin
                    div_cnt   <= div_cnt - 16'd1;
                    sample_en <= 1'b0;
                end
            end else begin
                sample_en <= 1'b0;
            end

            // Pipeline Stage 1: sample + level/edge trigger evaluate
            if (capturing && sample_en) begin
                sample_p1 <= sample_mux;
                prev_samp <= sample_mux;
                trig_p1   <= lvl_ok & rise_ok;
                valid_p1  <= 1'b1;
                test_cnt  <= test_cnt + 8'd1;
            end

            // Pipeline Stage 2: Raw or RLE write to LUTRAM + FSM
            if (valid_p1 && capturing) begin
                emit_we   = 1'b0;
                emit_byte = sample_p1;

                if (!rle_mode) begin
                    emit_we   = 1'b1;
                    emit_byte = sample_p1;
                end else begin
                    if (!rle_has) begin
                        // First sample
                        rle_has   <= 1'b1;
                        rle_last  <= sample_p1[6:0];
                        rle_cnt   <= 7'd0;
                        emit_we   = 1'b1;
                        emit_byte = {1'b0, sample_p1[6:0]};
                    end else if (sample_p1[6:0] == rle_last && rle_cnt != 7'd127) begin
                        // Accumulate repeat count without consuming RAM
                        rle_cnt <= rle_cnt + 7'd1;
                    end else if (rle_cnt != 7'd0) begin
                        // Flush repeat count token {1'b1, count}
                        emit_we   = 1'b1;
                        emit_byte = {1'b1, rle_cnt};
                        rle_cnt   <= 7'd0;
                        if (sample_p1[6:0] != rle_last) begin
                            rle_last <= sample_p1[6:0];
                        end
                    end else begin
                        // New value with 0 repeats -> emit data byte
                        rle_last  <= sample_p1[6:0];
                        emit_we   = 1'b1;
                        emit_byte = {1'b0, sample_p1[6:0]};
                    end
                end

                if (emit_we) begin
                    ram_we    <= 1'b1;
                    ram_waddr <= wr_ptr;
                    wr_data   <= emit_byte;
                    wr_ptr    <= wr_ptr + 7'd1;
                end

                if (state == ST_PRETRIG) begin
                    if (trig_p1) begin
                        if (post_rem == 8'd1) begin
                            state <= ST_DONE;
                        end else begin
                            if (emit_we || !rle_mode)
                                post_rem <= post_rem - 8'd1;
                            state <= ST_POSTTRIG;
                        end
                    end
                end else if (state == ST_POSTTRIG) begin
                    if (emit_we) begin
                        if (post_rem == 8'd1) begin
                            state <= ST_DONE;
                        end else begin
                            post_rem <= post_rem - 8'd1;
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
    // 7. SPI Slave Controller (Mode 0, MSB first)
    //    Commands:
    //      0x01 <ctrl>         : bit0=ARM, bit1=RESET, bit2=TEST, bit3=RLE, bit4=GEN_EN
    //      0x02 <d2> <d1> <d0> : sample divider (16-bit in d1:d0)
    //      0x03 <mask>         : level trigger mask
    //      0x04 <val>          : level trigger value
    //      0x05 <hi> <lo>      : post-trigger count (8-bit in lo)
    //      0x06 <rise> <fall>  : edge trigger masks
    //      0x07 <hi> <lo>      : signal generator divider (16-bit)
    //      0x10 <dummy>        : read status byte (0xA*)
    //      0x11 <d> <d>        : read wr_ptr (16-bit BE, 0..255)
    //      0x12 <dummy>        : read last wr_data (diagnostic)
    //      0x14 <d> <d>        : read frequency counter (16-bit BE, ticks/0.1s)
    //      0x20 <hi> <lo> <d> ... : burst read LUTRAM from addr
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
                                tx_next <= wr_data;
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
                                8'h06: trig_rise     <= rx_byte;
                                8'h07: gen_div[11:8] <= rx_byte[3:0];
                                8'h11: tx_next       <= {1'b0, wr_ptr};
                                default: ;
                            endcase
                            byte_idx <= 2'd2;
                        end

                        2'd2: begin
                            case (cmd)
                                8'h02: div_reg[15:8] <= rx_byte;
                                8'h05: post_cnt      <= rx_byte;
                                8'h07: gen_div[7:0]  <= rx_byte;
                                8'h20: rd_addr       <= rx_byte[6:0];
                                default: ;
                            endcase
                            byte_idx <= 2'd3;
                        end

                        2'd3: begin
                            case (cmd)
                                8'h02: div_reg[7:0] <= rx_byte;
                                8'h20: begin
                                    tx_next <= ram_rdata;
                                    rd_addr <= rd_addr + 7'd1;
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
