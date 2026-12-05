// ITCH 5.0 parser: length-prefixed byte stream in, decoded order events out.
//
// Input framing matches Nasdaq's sample files: a 2-byte big-endian length,
// then that many message bytes. The parser takes one byte per clock when
// in_valid is high and never stalls (in_ready is always 1).
//
// For the seven book messages (A F E C X D U) it raises ev_valid for one
// cycle, the clock after the last byte of the message arrives. Every other
// message type is skipped using its length prefix, so new or unknown types
// cannot knock the parser out of sync.
//
// Output fields match tb/vectors/parser.hex from model/golden.py:
//   type locate ref new_ref side shares price
// side is 1 for buy, 0 for sell or not applicable. Fields a type does not
// carry are 0.

module itch_parser #(
    parameter int MAX_BYTES = 40   // longest book message (F)
) (
    input  logic        clk,
    input  logic        rst,

    input  logic        in_valid,
    input  logic [7:0]  in_data,
    output logic        in_ready,

    output logic        ev_valid,
    output logic [7:0]  ev_type,
    output logic [15:0] ev_locate,
    output logic [63:0] ev_ref,
    output logic [63:0] ev_new_ref,
    output logic        ev_side,
    output logic [31:0] ev_shares,
    output logic [31:0] ev_price
);

    assign in_ready = 1'b1;

    typedef enum logic [1:0] {LEN_HI, LEN_LO, BODY} state_t;
    state_t state;

    logic [15:0] len;          // message length from the prefix
    logic [15:0] cnt;          // index of the next body byte
    logic [7:0]  msg [MAX_BYTES];
    logic        done;         // full message is in msg[]

    wire take = in_valid && in_ready;
    wire last = (state == BODY) && take && (cnt == len - 16'd1);

    // ------------------------------------------------------------ framing

    always_ff @(posedge clk) begin
        if (rst) begin
            state <= LEN_HI;
            len   <= '0;
            cnt   <= '0;
            done  <= 1'b0;
        end else begin
            done <= last;
            if (take) begin
                case (state)
                    LEN_HI: begin
                        len[15:8] <= in_data;
                        state     <= LEN_LO;
                    end
                    LEN_LO: begin
                        len[7:0] <= in_data;
                        cnt      <= '0;
                        // A zero-length message has no body: stay in framing.
                        state    <= ({len[15:8], in_data} == 16'd0) ? LEN_HI : BODY;
                    end
                    BODY: begin
                        cnt <= cnt + 16'd1;
                        if (last) state <= LEN_HI;
                    end
                    default: state <= LEN_HI;
                endcase
            end
        end
    end

    // Store body bytes. Bytes past MAX_BYTES belong to long non-book messages
    // and are dropped.
    always_ff @(posedge clk) begin
        if (state == BODY && take && cnt < 16'(MAX_BYTES))
            msg[cnt[5:0]] <= in_data;
    end

    // ------------------------------------------------------------ decode
    //
    // Byte offsets in the message (type byte is offset 0):
    //   header   type 0, locate 1-2, tracking 3-4, timestamp 5-10
    //   A, F     ref 11-18, side 19, shares 20-23, stock 24-31, price 32-35
    //   E        ref 11-18, shares 19-22
    //   C        ref 11-18, shares 19-22, match 23-30, printable 31, price 32-35
    //   X        ref 11-18, shares 19-22
    //   D        ref 11-18
    //   U        ref 11-18, new_ref 19-26, shares 27-30, price 31-34

    function automatic logic [31:0] be32(input int o);
        return {msg[o], msg[o+1], msg[o+2], msg[o+3]};
    endfunction

    function automatic logic [63:0] be64(input int o);
        return {msg[o],   msg[o+1], msg[o+2], msg[o+3],
                msg[o+4], msg[o+5], msg[o+6], msg[o+7]};
    endfunction

    logic        is_book;
    logic [63:0] d_new_ref;
    logic        d_side;
    logic [31:0] d_shares, d_price;

    always_comb begin
        is_book   = 1'b1;
        d_new_ref = '0;
        d_side    = 1'b0;
        d_shares  = '0;
        d_price   = '0;
        case (msg[0])
            "A", "F": begin
                d_side   = (msg[19] == "B");
                d_shares = be32(20);
                d_price  = be32(32);
            end
            "E", "X": d_shares = be32(19);
            "C": begin
                d_shares = be32(19);
                d_price  = be32(32);
            end
            "D": ;
            "U": begin
                d_new_ref = be64(19);
                d_shares  = be32(27);
                d_price   = be32(31);
            end
            default: is_book = 1'b0;
        endcase
    end

    // Register the event so the outputs come straight from flops.
    always_ff @(posedge clk) begin
        if (rst) begin
            ev_valid <= 1'b0;
        end else begin
            ev_valid <= done && is_book;
        end
        if (done) begin
            ev_type    <= msg[0];
            ev_locate  <= {msg[1], msg[2]};
            ev_ref     <= be64(11);
            ev_new_ref <= d_new_ref;
            ev_side    <= d_side;
            ev_shares  <= d_shares;
            ev_price   <= d_price;
        end
    end

endmodule
