// Testbench for rtl/itch_parser.sv.
//
// Feeds tb/vectors/stream.hex into the parser and checks every event
// against tb/vectors/parser.hex from model/golden.py.
//
// Plusargs:
//   +VEC=<dir>    vector directory (default tb/vectors)
//   +GAPS=<pct>   chance in percent that in_valid drops for a cycle (default 0)
//   +SEED=<n>     random seed for gaps (default 1)
//
// Prints PASS or FAIL with counts, and the cycles from a message's last
// byte to its event.

`timescale 1ns/1ps

module tb_itch_parser;

    localparam int MAX_STREAM = 4_000_000;

    logic clk = 0, rst = 1;
    always #5 clk = ~clk;   // 100 MHz, the Basys 3 board clock

    logic        in_valid = 0, in_ready;
    logic [7:0]  in_data  = 0;
    logic        ev_valid;
    logic [7:0]  ev_type;
    logic [15:0] ev_locate;
    logic [63:0] ev_ref, ev_new_ref;
    logic        ev_side;
    logic [31:0] ev_shares, ev_price;

    itch_parser dut (.*);

    logic [7:0] stream [MAX_STREAM];
    int n_bytes;

    string vec = "tb/vectors";
    int gaps = 0, seed = 1;
    int fd;

    int n_ok = 0, n_bad = 0, n_extra = 0;
    longint cyc = 0;
    longint stamps[$];   // cycle each book message's last byte was taken
    int lat_min = 1 << 30, lat_max = 0;
    bit feeding_done = 0;

    always @(posedge clk) cyc <= cyc + 1;

    // ------------------------------------------------------------ checker

    always @(posedge clk) begin
        if (!rst && ev_valid) begin
            int r, e_type, e_side;
            logic [15:0] e_loc;
            logic [63:0] e_ref, e_new;
            logic [31:0] e_sh, e_px;
            int lat;
            lat = (stamps.size() > 0) ? int'(cyc - stamps.pop_front()) : -1;
            if (lat < lat_min) lat_min = lat;
            if (lat > lat_max) lat_max = lat;

            r = $fscanf(fd, "%h %h %h %h %h %h %h\n",
                        e_type, e_loc, e_ref, e_new, e_side, e_sh, e_px);
            if (r != 7) begin
                n_extra++;
                if (n_extra <= 5)
                    $display("EXTRA event type=%c ref=%0d", ev_type, ev_ref);
            end else if (ev_type == e_type[7:0] && ev_locate == e_loc &&
                         ev_ref == e_ref && ev_new_ref == e_new &&
                         ev_side == e_side[0] && ev_shares == e_sh && ev_price == e_px) begin
                n_ok++;
            end else begin
                n_bad++;
                if (n_bad <= 5) begin
                    $display("MISMATCH at event %0d", n_ok + n_bad);
                    $display("  got  %c loc=%0d ref=%0d new=%0d side=%0d sh=%0d px=%0d",
                             ev_type, ev_locate, ev_ref, ev_new_ref, ev_side, ev_shares, ev_price);
                    $display("  want %c loc=%0d ref=%0d new=%0d side=%0d sh=%0d px=%0d",
                             e_type[7:0], e_loc, e_ref, e_new, e_side, e_sh, e_px);
                end
            end
        end
    end

    // ------------------------------------------------------------ driver

    initial begin
        int i, r, missing, pos, flen;
        logic [8*200-1:0] rest;
        bit is_last_book;
        logic [7:0] b;

        void'($value$plusargs("VEC=%s", vec));
        void'($value$plusargs("GAPS=%d", gaps));
        void'($value$plusargs("SEED=%d", seed));

        // Count stream bytes, then load them.
        fd = $fopen({vec, "/stream.hex"}, "r");
        if (fd == 0) $fatal(1, "cannot open %s/stream.hex", vec);
        n_bytes = 0;
        while ($fscanf(fd, "%h\n", b) == 1) begin
            stream[n_bytes] = b;
            n_bytes++;
        end
        $fclose(fd);

        fd = $fopen({vec, "/parser.hex"}, "r");
        if (fd == 0) $fatal(1, "cannot open %s/parser.hex", vec);

        repeat (4) @(posedge clk);
        rst <= 0;
        @(posedge clk);

        // pos tracks where we are in the current frame so the driver knows
        // which byte ends a book message, for the latency stamp.
        i = 0; pos = 0; flen = 0;
        void'($urandom(seed));
        while (i < n_bytes) begin
            is_last_book = 0;
            if (gaps > 0 && ($urandom % 100) < gaps) begin
                in_valid <= 0;
            end else begin
                in_valid <= 1;
                in_data  <= stream[i];
                if (pos == 0) flen = stream[i] << 8;
                else if (pos == 1) flen = flen | stream[i];
                if (pos >= 2 && pos == flen + 1) begin
                    case (stream[i - flen + 1])
                        "A", "F", "E", "C", "X", "D", "U": is_last_book = 1;
                        default: is_last_book = 0;
                    endcase
                    pos = 0;
                end else begin
                    pos++;
                end
                i++;
            end
            @(posedge clk);
            if (is_last_book) stamps.push_back(cyc);
        end
        in_valid <= 0;
        repeat (8) @(posedge clk);

        // Anything left in parser.hex was never emitted.
        missing = 0;
        while ($fgets(rest, fd) > 0) missing++;
        $fclose(fd);

        $display("bytes=%0d events_ok=%0d mismatched=%0d extra=%0d missing=%0d gaps=%0d%%",
                 n_bytes, n_ok, n_bad, n_extra, missing, gaps);
        $display("latency last byte -> ev_valid: min=%0d max=%0d cycles", lat_min, lat_max);
        if (n_bad == 0 && n_extra == 0 && missing == 0 && n_ok > 0)
            $display("PASS");
        else
            $display("FAIL");
        $finish;
    end

endmodule
