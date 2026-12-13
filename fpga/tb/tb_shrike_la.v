`timescale 1ns/1ps

module tb_shrike_la;
    wire       clk_en;
    reg        spi_sck = 0;
    reg        spi_cs_n = 1;
    reg        spi_mosi = 0;
    wire       spi_miso;
    reg  [7:0] probe = 8'h00;
    wire       gen_out;
    wire       led;

    shrike_la_top dut (
        .clk_en   (clk_en),
        .spi_sck  (spi_sck),
        .spi_cs_n (spi_cs_n),
        .spi_mosi (spi_mosi),
        .spi_miso (spi_miso),
        .probe    (probe),
        .gen_out  (gen_out),
        .led      (led)
    );

    // SPI Mode 0 transfer @ 2 MHz (500 ns period)
    task spi_xfer_byte(input [7:0] tx, output [7:0] rx);
        integer i;
        begin
            rx = 8'h00;
            for (i = 7; i >= 0; i = i - 1) begin
                spi_mosi = tx[i];
                #250;
                spi_sck = 1'b1;
                rx[i] = spi_miso;
                #250;
                spi_sck = 1'b0;
            end
        end
    endtask

    task spi_write1(input [7:0] cmd, input [7:0] d0);
        reg [7:0] dummy;
        begin
            spi_cs_n = 1'b0; #200;
            spi_xfer_byte(cmd, dummy);
            spi_xfer_byte(d0, dummy);
            #200; spi_cs_n = 1'b1; #400;
        end
    endtask

    task spi_write2(input [7:0] cmd, input [7:0] d0, input [7:0] d1);
        reg [7:0] dummy;
        begin
            spi_cs_n = 1'b0; #200;
            spi_xfer_byte(cmd, dummy);
            spi_xfer_byte(d0, dummy);
            spi_xfer_byte(d1, dummy);
            #200; spi_cs_n = 1'b1; #400;
        end
    endtask

    task spi_write3(input [7:0] cmd, input [7:0] d0, input [7:0] d1, input [7:0] d2);
        reg [7:0] dummy;
        begin
            spi_cs_n = 1'b0; #200;
            spi_xfer_byte(cmd, dummy);
            spi_xfer_byte(d0, dummy);
            spi_xfer_byte(d1, dummy);
            spi_xfer_byte(d2, dummy);
            #200; spi_cs_n = 1'b1; #400;
        end
    endtask

    task spi_read_status(output [7:0] st);
        reg [7:0] dummy;
        begin
            spi_cs_n = 1'b0; #200;
            spi_xfer_byte(8'h10, dummy);
            spi_xfer_byte(8'h00, st);
            #200; spi_cs_n = 1'b1; #400;
        end
    endtask

    task spi_read_wrptr(output [15:0] ptr);
        reg [7:0] dummy, hi, lo;
        begin
            spi_cs_n = 1'b0; #200;
            spi_xfer_byte(8'h11, dummy);
            spi_xfer_byte(8'h00, hi);
            spi_xfer_byte(8'h00, lo);
            ptr = {hi, lo};
            #200; spi_cs_n = 1'b1; #400;
        end
    endtask

    reg [7:0]  st;
    reg [15:0] wrp;
    reg [7:0]  buf_rx [0:31];
    reg [7:0]  dummy;
    integer    k;
    integer    errors = 0;
    integer    gen_toggles = 0;
    reg        gen_prev = 0;

    initial begin
        #500;

        // 1. Check initial status magic (0xA0)
        spi_read_status(st);
        $display("[TEST 1] Initial status = 0x%02x (expect 0xA0)", st);
        if (st !== 8'hA0) errors = errors + 1;

        // 2. Test Mode raw capture (25 MHz, trig on 0x10, post_cnt=16)
        spi_write3(8'h02, 8'h00, 8'h00, 8'h00); // div = 0 (25 MHz)
        spi_write1(8'h03, 8'hFF);               // trig_mask = 0xFF
        spi_write1(8'h04, 8'h10);               // trig_val  = 0x10
        spi_write2(8'h06, 8'h00, 8'h00);        // no edge mask
        spi_write2(8'h05, 8'h00, 8'h10);        // post_cnt  = 16
        spi_write1(8'h01, 8'h05);               // ARM | TEST_MODE

        #3000;
        spi_read_status(st);
        spi_read_wrptr(wrp);
        $display("[TEST 2] Raw capture status = 0x%02x (expect 0xA4), wr_ptr = %0d (expect 32)", st, wrp);
        if (st !== 8'hA4 || wrp !== 16'd32) errors = errors + 1;

        // Burst read 32 bytes from addr 0
        spi_cs_n = 1'b0; #200;
        spi_xfer_byte(8'h20, dummy);
        spi_xfer_byte(8'h00, dummy);
        spi_xfer_byte(8'h00, dummy);
        spi_xfer_byte(8'h00, dummy);
        for (k = 0; k < 32; k = k + 1) spi_xfer_byte(8'h00, buf_rx[k]);
        #200; spi_cs_n = 1'b1; #400;

        for (k = 0; k < 32; k = k + 1) begin
            if (buf_rx[k] !== k[7:0]) begin
                $display("FAIL: RAM[%0d] = 0x%02x, expected 0x%02x", k, buf_rx[k], k[7:0]);
                errors = errors + 1;
            end
        end

        // 3. Rising-edge trigger on bit 0 + RLE mode capture
        spi_write1(8'h01, 8'h02);               // SOFT_RESET
        spi_write3(8'h02, 8'h00, 8'h00, 8'h00); // div = 0
        spi_write1(8'h03, 8'h00);               // level mask = 0
        spi_write2(8'h06, 8'h01, 8'h00);        // trig_rise = bit 0
        spi_write2(8'h05, 8'h00, 8'h04);        // post_cnt = 4 RLE tokens
        probe = 8'h00;
        spi_write1(8'h01, 8'h09);               // ARM | RLE_MODE

        #400;
        probe = 8'h01; // Rising edge on bit 0!
        #600;          // Hold 0x01 for ~15 cycles -> generates RLE count token
        probe = 8'h03;
        #600;
        probe = 8'h07;
        #600;
        probe = 8'h0F;
        #1000;

        spi_read_status(st);
        spi_read_wrptr(wrp);
        $display("[TEST 3] Edge+RLE capture status = 0x%02x (expect 0xAC), wr_ptr = %0d", st, wrp);
        if (st !== 8'hAC) errors = errors + 1;

        // 4. Signal Generator on GPIO0 (gen_div = 4 -> 25MHz/(2*5) = 2.5 MHz)
        spi_write2(8'h07, 8'h00, 8'h04);
        spi_write1(8'h01, 8'h12); // GEN_EN | RESET
        gen_prev = gen_out;
        for (k = 0; k < 20; k = k + 1) begin
            #100;
            if (gen_out !== gen_prev) begin
                gen_toggles = gen_toggles + 1;
                gen_prev = gen_out;
            end
        end
        $display("[TEST 4] Signal generator toggles = %0d (expect >= 4)", gen_toggles);
        if (gen_toggles < 4) errors = errors + 1;

        if (errors == 0)
            $display("=== ALL FPGA v2.0 SIMULATION TESTS PASSED ===");
        else
            $display("=== FAILED WITH %0d ERRORS ===", errors);

        $finish;
    end
endmodule
