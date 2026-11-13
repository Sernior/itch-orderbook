#include "itch/framer.hpp"
#include "itch/messages.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace itch;
using namespace itch::parser;
using Bytes = std::vector<std::byte>;

// Exact-size buffer (capacity == size), so ASan flags any read past the end.
Bytes bytes(std::initializer_list<int> values) {
    Bytes out(values.size());
    std::size_t i = 0;
    for (int const v : values) {
        out[i++] = static_cast<std::byte>(v);
    }
    return out;
}

// The first N bytes of `b` as a fixed-size span, the form the decoders take. Checked under
// _GLIBCXX_ASSERTIONS if `b` is shorter.
template <std::size_t N>
std::span<std::byte const, N> fixed(Bytes const& b) {
    return std::span<std::byte const>(b).first<N>();
}

// Messages without the 2-byte length prefix: they start at the type byte, as the framer
// hands them over.

// First Add Order of 12302019.NASDAQ_ITCH50 (file offset 6,822,020): locate 496, tracking 0,
// timestamp 14,400,000,724,386 (04:00:00.000724386), order 8881, 'B', 2000 shares,
// "ARGX    ", price 1,605,800 ($160.5800).
Bytes const real_add_order = bytes({
    0x41, 0x01, 0xf0, 0x00, 0x00, 0x0d, 0x18, 0xc2, 0xed, 0x8d, 0xa2, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0xb1, 0x42, 0x00, 0x00, 0x07, 0xd0,
    0x41, 0x52, 0x47, 0x58, 0x20, 0x20, 0x20, 0x20, 0x00, 0x18, 0x80, 0xa8});

// Add Order built by hand from the spec: locate 13, tracking 0, timestamp 34,200,000,001,234
// (09:30:00.000001234), order 4242, 'S', 300 shares, "AAPL    ", price 1,895,000 ($189.50).
Bytes const hand_add_order = bytes({
    0x41, 0x00, 0x0d, 0x00, 0x00, 0x1f, 0x1a, 0xce, 0xd9, 0xf4, 0xd2, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x92, 0x53, 0x00, 0x00, 0x01, 0x2c,
    0x41, 0x41, 0x50, 0x4c, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1c, 0xea, 0x58});

// Stock Directory of AAPL in 12302019.NASDAQ_ITCH50 (file offset 506): locate 13, tracking 0,
// timestamp 11,354,325,932,483 (03:09:14.325932483), "AAPL    ", market category 'Q',
// financial status 'N', round lot 100, round lots only 'N', classification 'C', sub-type "Z ",
// authenticity 'P', short sale threshold 'N', IPO 'N', LULD tier '1', ETP 'N', leverage 0,
// inverse 'N'.
Bytes const real_stock_directory = bytes({
    0x52, 0x00, 0x0d, 0x00, 0x00, 0x0a, 0x53, 0xa2, 0x90, 0x59, 0xc3, 0x41, 0x41,
    0x50, 0x4c, 0x20, 0x20, 0x20, 0x20, 0x51, 0x4e, 0x00, 0x00, 0x00, 0x64, 0x4e,
    0x43, 0x5a, 0x20, 0x50, 0x4e, 0x4e, 0x31, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x4e});

// First Add Order with MPID of 12302019.NASDAQ_ITCH50 (file offset 6,846,591): locate 8899,
// tracking 0, timestamp 14,400,063,421,370 (04:00:00.063421370), order 15732, 'S', 100 shares,
// "ZVZZT   ", price 15,300,000 ($1530.0000), attribution "LEHM".
Bytes const real_add_order_with_mpid = bytes({
    0x46, 0x22, 0xc3, 0x00, 0x00, 0x0d, 0x18, 0xc6, 0xaa, 0x3b, 0xba, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x3d, 0x74, 0x53, 0x00, 0x00, 0x00, 0x64, 0x5a, 0x56, 0x5a, 0x5a,
    0x54, 0x20, 0x20, 0x20, 0x00, 0xe9, 0x75, 0xa0, 0x4c, 0x45, 0x48, 0x4d});

// First Order Executed of 12302019.NASDAQ_ITCH50 (file offset 6,883,212): locate 6966, tracking 2,
// timestamp 14,400,303,314,576 (04:00:00.303314576), order 39411, 3 shares, match 17791.
Bytes const real_order_executed = bytes({
    0x45, 0x1b, 0x36, 0x00, 0x02, 0x0d, 0x18, 0xd4, 0xf6, 0xb6, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x99, 0xf3, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x7f});

// First Order Executed with Price of 12302019.NASDAQ_ITCH50 (file offset 159,367,241): locate
// 7603, tracking 1, timestamp 34,086,523,596,953 (09:28:06.523596953), order 9,489,356,
// 100 shares, match 50460, printable 'N', price 41,800 ($4.1800).
Bytes const real_order_executed_with_price = bytes({
    0x43, 0x1d, 0xb3, 0x00, 0x01, 0x1f, 0x00, 0x63, 0x21, 0x70, 0x99, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x90, 0xcb, 0xcc, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc5,
    0x1c, 0x4e, 0x00, 0x00, 0xa3, 0x48});

// First Order Cancel of 12302019.NASDAQ_ITCH50 (file offset 6,841,168): locate 5301, tracking 0,
// timestamp 14,400,033,107,916 (04:00:00.033107916), order 8499, 500 shares cancelled.
Bytes const real_order_cancel = bytes({
    0x58, 0x14, 0xb5, 0x00, 0x00, 0x0d, 0x18, 0xc4, 0xdb, 0xaf, 0xcc, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x33, 0x00, 0x00, 0x01, 0xf4});

// Order Delete of the first Add Order above, ARGX order 8881 (file offset 7,380,535): locate 496,
// tracking 0, timestamp 14,454,299,651,383 (04:00:54.299651383).
Bytes const real_order_delete = bytes({
    0x44, 0x01, 0xf0, 0x00, 0x00, 0x0d, 0x25, 0x67, 0x65, 0x6d,
    0x37, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0xb1});

// First Order Replace of 12302019.NASDAQ_ITCH50 (file offset 6,840,637): locate 3816, tracking 0,
// timestamp 14,400,031,359,987 (04:00:00.031359987), order 70 becomes order 13502, 500 shares,
// price 391,400 ($39.1400).
Bytes const real_order_replace = bytes({
    0x55, 0x0e, 0xe8, 0x00, 0x00, 0x0d, 0x18, 0xc4, 0xc1, 0x03, 0xf3, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0xbe, 0x00, 0x00, 0x01, 0xf4, 0x00,
    0x05, 0xf8, 0xe8});

// System Event "start of market hours" of 12302019.NASDAQ_ITCH50 (file offset 226,690,283):
// locate 0, tracking 0, timestamp 34,200,000,075,566 (09:30:00.000075566), event 'Q'.
Bytes const real_system_event = bytes({
    0x53, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x1a, 0xce, 0xdb, 0x17, 0x2e, 0x51});

// First halt of 12302019.NASDAQ_ITCH50 (file offset 416,022): locate 1039, tracking 0,
// timestamp 11,354,748,563,937 (03:09:14.748563937), "BRQS    ", state 'H', reason "    ".
Bytes const real_stock_trading_action = bytes({
    0x48, 0x04, 0x0f, 0x00, 0x00, 0x0a, 0x53, 0xbb, 0xc1, 0x31, 0xe1, 0x42, 0x52,
    0x51, 0x53, 0x20, 0x20, 0x20, 0x20, 0x48, 0x20, 0x20, 0x20, 0x20, 0x20});

// First Trade of 12302019.NASDAQ_ITCH50 (file offset 6,906,707): locate 2764, tracking 2,
// timestamp 14,400,900,567,218 (04:00:00.900567218), order 0, 'B', 10 shares, "FCEL    ",
// price 13,200 ($1.3200), match 17796.
Bytes const real_trade = bytes({
    0x50, 0x0a, 0xcc, 0x00, 0x02, 0x0d, 0x18, 0xf8, 0x90, 0x10, 0xb2, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x0a, 0x46, 0x43, 0x45, 0x4c, 0x20, 0x20,
    0x20, 0x20, 0x00, 0x00, 0x33, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x84});

// AAPL's closing cross in 12302019.NASDAQ_ITCH50 (file offset 8,193,270,604): locate 13,
// tracking 21, timestamp 57,600,473,145,631 (16:00:00.473145631), 1,335,177 shares,
// "AAPL    ", price 2,915,200 ($291.5200), match 7,275,128, type 'C'.
Bytes const real_cross_trade = bytes({
    0x51, 0x00, 0x0d, 0x00, 0x15, 0x34, 0x63, 0x27, 0xbd, 0xa1, 0x1f, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x14, 0x5f, 0x89, 0x41, 0x41, 0x50, 0x4c, 0x20, 0x20, 0x20, 0x20, 0x00,
    0x2c, 0x7b, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x6f, 0x02, 0x78, 0x43});

// A NOII ('I', 50 bytes), recognised but not decoded: only the type and length matter.
Bytes noii_message() {
    Bytes msg(50);
    msg[0] = std::byte{'I'};
    return msg;
}

// --- Header ---------------------------------------------------------------------------

// The timestamp is read together with the tracking number, which is then masked off: a
// non-zero tracking number must not leak into the timestamp, and all 48 bits must survive.
TEST(ParserHeader, TimestampAtMaximumWithTrackingNumber) {
    Bytes const header = bytes({0x52, 0x00, 0x0d, 0xab, 0xcd,
                                0xff, 0xff, 0xff, 0xff, 0xff, 0xff});
    Header const h = decode_header(fixed<11>(header));
    EXPECT_EQ(h.type, MessageType::stock_directory);
    EXPECT_EQ(h.locate, Locate{0x000d});
    EXPECT_EQ(h.tracking, Tracking{0xabcd});
    EXPECT_EQ(h.timestamp, Timestamp{0xffff'ffff'ffff}); // 2^48 - 1
}

// --- 'A' Add Order --------------------------------------------------------------------

TEST(ParserAddOrder, DecodesRealMessage) {
    ASSERT_EQ(real_add_order.size(), 36u);
    AddOrder const m = decode_add_order(fixed<36>(real_add_order));
    EXPECT_EQ(m.header.type, MessageType::add_order);
    EXPECT_EQ(m.header.locate, Locate{0x01f0});                  // 496
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'c2ed'8da2});  // 14,400,000,724,386
    EXPECT_EQ(m.order_reference, OrderReference{0x22b1});        // 8881
    EXPECT_EQ(m.buy_sell, BuySell::buy);
    EXPECT_EQ(m.shares, Shares{0x07d0});                         // 2000
    EXPECT_EQ(m.stock, StockSymbol{0x4152'4758'2020'2020});      // "ARGX    "
    EXPECT_EQ(m.price, Price{0x0018'80a8});                      // 1,605,800
}

// Timestamp above 2^32: a 32-bit truncation would show up here.
TEST(ParserAddOrder, DecodesHandBuiltMessage) {
    ASSERT_EQ(hand_add_order.size(), 36u);
    AddOrder const m = decode_add_order(fixed<36>(hand_add_order));
    EXPECT_EQ(m.header.type, MessageType::add_order);
    EXPECT_EQ(m.header.locate, Locate{0x000d});                  // 13
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x1f1a'ced9'f4d2});  // 34,200,000,001,234
    EXPECT_EQ(m.order_reference, OrderReference{0x1092});        // 4242
    EXPECT_EQ(m.buy_sell, BuySell::sell);
    EXPECT_EQ(m.shares, Shares{0x012c});                         // 300
    EXPECT_EQ(m.stock, StockSymbol{0x4141'504c'2020'2020});      // "AAPL    "
    EXPECT_EQ(m.price, Price{0x001c'ea58});                      // 1,895,000
}

// Every byte holds its own offset, so each field reads back as the offsets it spans: a wrong
// offset, width or byte order in any field shows up. The decoder does not check values, so
// the type and side bytes need not be valid.
TEST(ParserAddOrder, EveryByteIsItsOffset) {
    Bytes msg(36);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    AddOrder const m = decode_add_order(fixed<36>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.buy_sell, BuySell{0x13});
    EXPECT_EQ(m.shares, Shares{0x1415'1617});
    EXPECT_EQ(m.stock, StockSymbol{0x1819'1a1b'1c1d'1e1f});
    EXPECT_EQ(m.price, Price{0x2021'2223});
}

// --- 'R' Stock Directory --------------------------------------------------------------

TEST(ParserStockDirectory, DecodesRealMessage) {
    ASSERT_EQ(real_stock_directory.size(), 39u);
    StockDirectory const m = decode_stock_directory(fixed<39>(real_stock_directory));
    EXPECT_EQ(m.header.type, MessageType::stock_directory);
    EXPECT_EQ(m.header.locate, Locate{0x000d});                    // 13
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0a53'a290'59c3});    // 11,354,325,932,483
    EXPECT_EQ(m.stock, StockSymbol{0x4141'504c'2020'2020});        // "AAPL    "
    EXPECT_EQ(m.market_category, MarketCategory{0x51});            // 'Q'
    EXPECT_EQ(m.financial_status, FinancialStatus{0x4e});          // 'N'
    EXPECT_EQ(m.round_lot_size, RoundLotSize{0x0000'0064});        // 100
    EXPECT_EQ(m.round_lots_only, RoundLotsOnly{0x4e});             // 'N'
    EXPECT_EQ(m.issue_classification, IssueClassification{0x43});  // 'C'
    EXPECT_EQ(m.issue_sub_type, IssueSubType{0x5a20});             // "Z "
    EXPECT_EQ(m.authenticity, Authenticity{0x50});                 // 'P'
    EXPECT_EQ(m.short_sale_threshold, ShortSaleThreshold{0x4e});   // 'N'
    EXPECT_EQ(m.ipo_flag, IPOFlag{0x4e});                          // 'N'
    EXPECT_EQ(m.luld_tier, LULDTier{0x31});                        // '1'
    EXPECT_EQ(m.etp_flag, ETPFlag{0x4e});                          // 'N'
    EXPECT_EQ(m.etp_leverage_factor, ETPLeverageFactor{0x0000'0000});
    EXPECT_EQ(m.inverse_indicator, InverseIndicator{0x4e});        // 'N'
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserStockDirectory, EveryByteIsItsOffset) {
    Bytes msg(39);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    StockDirectory const m = decode_stock_directory(fixed<39>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.stock, StockSymbol{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.market_category, MarketCategory{0x13});
    EXPECT_EQ(m.financial_status, FinancialStatus{0x14});
    EXPECT_EQ(m.round_lot_size, RoundLotSize{0x1516'1718});
    EXPECT_EQ(m.round_lots_only, RoundLotsOnly{0x19});
    EXPECT_EQ(m.issue_classification, IssueClassification{0x1a});
    EXPECT_EQ(m.issue_sub_type, IssueSubType{0x1b1c});
    EXPECT_EQ(m.authenticity, Authenticity{0x1d});
    EXPECT_EQ(m.short_sale_threshold, ShortSaleThreshold{0x1e});
    EXPECT_EQ(m.ipo_flag, IPOFlag{0x1f});
    EXPECT_EQ(m.luld_tier, LULDTier{0x20});
    EXPECT_EQ(m.etp_flag, ETPFlag{0x21});
    EXPECT_EQ(m.etp_leverage_factor, ETPLeverageFactor{0x2223'2425});
    EXPECT_EQ(m.inverse_indicator, InverseIndicator{0x26});
}

// --- 'F' Add Order with MPID ---------------------------------------------------------

TEST(ParserAddOrderWithMPID, DecodesRealMessage) {
    ASSERT_EQ(real_add_order_with_mpid.size(), 40u);
    AddOrderWithMPID const m =
        decode_add_order_with_mpid(fixed<40>(real_add_order_with_mpid));
    EXPECT_EQ(m.header.type, MessageType::add_order_with_mpid);
    EXPECT_EQ(m.header.locate, Locate{0x22c3});                  // 8899
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'c6aa'3bba});  // 14,400,063,421,370
    EXPECT_EQ(m.order_reference, OrderReference{0x3d74});        // 15732
    EXPECT_EQ(m.buy_sell, BuySell::sell);
    EXPECT_EQ(m.shares, Shares{0x0064});                         // 100
    EXPECT_EQ(m.stock, StockSymbol{0x5a56'5a5a'5420'2020});      // "ZVZZT   "
    EXPECT_EQ(m.price, Price{0x00e9'75a0});                      // 15,300,000
    EXPECT_EQ(m.attribution, Attribution{0x4c45'484d});          // "LEHM"
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserAddOrderWithMPID, EveryByteIsItsOffset) {
    Bytes msg(40);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    AddOrderWithMPID const m = decode_add_order_with_mpid(fixed<40>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.buy_sell, BuySell{0x13});
    EXPECT_EQ(m.shares, Shares{0x1415'1617});
    EXPECT_EQ(m.stock, StockSymbol{0x1819'1a1b'1c1d'1e1f});
    EXPECT_EQ(m.price, Price{0x2021'2223});
    EXPECT_EQ(m.attribution, Attribution{0x2425'2627});
}

// --- 'E' Order Executed -------------------------------------------------------------

TEST(ParserOrderExecuted, DecodesRealMessage) {
    ASSERT_EQ(real_order_executed.size(), 31u);
    OrderExecuted const m = decode_order_executed(fixed<31>(real_order_executed));
    EXPECT_EQ(m.header.type, MessageType::order_executed);
    EXPECT_EQ(m.header.locate, Locate{0x1b36});                  // 6966
    EXPECT_EQ(m.header.tracking, Tracking{0x0002});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'd4f6'b690});  // 14,400,303,314,576
    EXPECT_EQ(m.order_reference, OrderReference{0x99f3});        // 39411
    EXPECT_EQ(m.executed_shares, Shares{0x0003});
    EXPECT_EQ(m.match_number, MatchNumber{0x457f});              // 17791
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserOrderExecuted, EveryByteIsItsOffset) {
    Bytes msg(31);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    OrderExecuted const m = decode_order_executed(fixed<31>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.executed_shares, Shares{0x1314'1516});
    EXPECT_EQ(m.match_number, MatchNumber{0x1718'191a'1b1c'1d1e});
}

// --- 'C' Order Executed with Price ---------------------------------------------------

TEST(ParserOrderExecutedWithPrice, DecodesRealMessage) {
    ASSERT_EQ(real_order_executed_with_price.size(), 36u);
    OrderExecutedWithPrice const m =
        decode_order_executed_with_price(fixed<36>(real_order_executed_with_price));
    EXPECT_EQ(m.header.type, MessageType::order_executed_with_price);
    EXPECT_EQ(m.header.locate, Locate{0x1db3});                  // 7603
    EXPECT_EQ(m.header.tracking, Tracking{0x0001});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x1f00'6321'7099});  // 34,086,523,596,953
    EXPECT_EQ(m.order_reference, OrderReference{0x0090'cbcc});   // 9,489,356
    EXPECT_EQ(m.executed_shares, Shares{0x0064});                // 100
    EXPECT_EQ(m.match_number, MatchNumber{0xc51c});              // 50460
    EXPECT_EQ(m.printable, Printable::no);
    EXPECT_EQ(m.execution_price, Price{0x0000'a348});            // 41,800
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserOrderExecutedWithPrice, EveryByteIsItsOffset) {
    Bytes msg(36);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    OrderExecutedWithPrice const m = decode_order_executed_with_price(fixed<36>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.executed_shares, Shares{0x1314'1516});
    EXPECT_EQ(m.match_number, MatchNumber{0x1718'191a'1b1c'1d1e});
    EXPECT_EQ(m.printable, Printable{0x1f});
    EXPECT_EQ(m.execution_price, Price{0x2021'2223});
}

// --- 'X' Order Cancel ---------------------------------------------------------------

TEST(ParserOrderCancel, DecodesRealMessage) {
    ASSERT_EQ(real_order_cancel.size(), 23u);
    OrderCancel const m = decode_order_cancel(fixed<23>(real_order_cancel));
    EXPECT_EQ(m.header.type, MessageType::order_cancel);
    EXPECT_EQ(m.header.locate, Locate{0x14b5});                  // 5301
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'c4db'afcc});  // 14,400,033,107,916
    EXPECT_EQ(m.order_reference, OrderReference{0x2133});        // 8499
    EXPECT_EQ(m.cancelled_shares, Shares{0x01f4});               // 500
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserOrderCancel, EveryByteIsItsOffset) {
    Bytes msg(23);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    OrderCancel const m = decode_order_cancel(fixed<23>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.cancelled_shares, Shares{0x1314'1516});
}

// --- 'D' Order Delete ---------------------------------------------------------------

TEST(ParserOrderDelete, DecodesRealMessage) {
    ASSERT_EQ(real_order_delete.size(), 19u);
    OrderDelete const m = decode_order_delete(fixed<19>(real_order_delete));
    EXPECT_EQ(m.header.type, MessageType::order_delete);
    EXPECT_EQ(m.header.locate, Locate{0x01f0});                  // 496
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d25'6765'6d37});  // 14,454,299,651,383
    EXPECT_EQ(m.order_reference, OrderReference{0x22b1});        // 8881
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset.
TEST(ParserOrderDelete, EveryByteIsItsOffset) {
    Bytes msg(19);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    OrderDelete const m = decode_order_delete(fixed<19>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
}

// --- 'U' Order Replace --------------------------------------------------------------

TEST(ParserOrderReplace, DecodesRealMessage) {
    ASSERT_EQ(real_order_replace.size(), 35u);
    OrderReplace const m = decode_order_replace(fixed<35>(real_order_replace));
    EXPECT_EQ(m.header.type, MessageType::order_replace);
    EXPECT_EQ(m.header.locate, Locate{0x0ee8});                    // 3816
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'c4c1'03f3});    // 14,400,031,359,987
    EXPECT_EQ(m.original_order_reference, OrderReference{0x0046});  // 70
    EXPECT_EQ(m.new_order_reference, OrderReference{0x34be});      // 13502
    EXPECT_EQ(m.shares, Shares{0x01f4});                           // 500
    EXPECT_EQ(m.price, Price{0x0005'f8e8});                        // 391,400
}

// Every byte holds its own offset: see ParserAddOrder.EveryByteIsItsOffset. Here it also
// catches the two order references swapped, which the types cannot.
TEST(ParserOrderReplace, EveryByteIsItsOffset) {
    Bytes msg(35);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    OrderReplace const m = decode_order_replace(fixed<35>(msg));
    EXPECT_EQ(m.header.type, MessageType{0x00});
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.original_order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.new_order_reference, OrderReference{0x1314'1516'1718'191a});
    EXPECT_EQ(m.shares, Shares{0x1b1c'1d1e});
    EXPECT_EQ(m.price, Price{0x1f20'2122});
}

// --- 'S' System Event ---------------------------------------------------------------

TEST(ParserSystemEvent, DecodesRealMessage) {
    ASSERT_EQ(real_system_event.size(), 12u);
    SystemEvent const m = decode_system_event(fixed<12>(real_system_event));
    EXPECT_EQ(m.header.type, MessageType::system_event);
    EXPECT_EQ(m.header.locate, Locate{0x0000});
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x1f1a'cedb'172e});  // 34,200,000,075,566
    EXPECT_EQ(m.event_code, EventCode::start_of_market_hours);
}

TEST(ParserSystemEvent, EveryByteIsItsOffset) {
    Bytes msg(12);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    SystemEvent const m = decode_system_event(fixed<12>(msg));
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.event_code, EventCode{0x0b});
}

// --- 'H' Stock Trading Action ---------------------------------------------------------

TEST(ParserStockTradingAction, DecodesRealMessage) {
    ASSERT_EQ(real_stock_trading_action.size(), 25u);
    StockTradingAction const m =
        decode_stock_trading_action(fixed<25>(real_stock_trading_action));
    EXPECT_EQ(m.header.type, MessageType::stock_trading_action);
    EXPECT_EQ(m.header.locate, Locate{0x040f});                  // 1039
    EXPECT_EQ(m.header.tracking, Tracking{0x0000});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0a53'bbc1'31e1});  // 11,354,748,563,937
    EXPECT_EQ(m.stock, StockSymbol{0x4252'5153'2020'2020});      // "BRQS    "
    EXPECT_EQ(m.trading_state, TradingState::halted);
    EXPECT_EQ(m.reason, TradingActionReason{0x2020'2020});       // "    "
}

// Byte 20 is reserved and not decoded, so no field reads back as 0x14.
TEST(ParserStockTradingAction, EveryByteIsItsOffset) {
    Bytes msg(25);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    StockTradingAction const m = decode_stock_trading_action(fixed<25>(msg));
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.stock, StockSymbol{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.trading_state, TradingState{0x13});
    EXPECT_EQ(m.reason, TradingActionReason{0x1516'1718});
}

// --- 'P' Trade ------------------------------------------------------------------------

TEST(ParserTrade, DecodesRealMessage) {
    ASSERT_EQ(real_trade.size(), 44u);
    Trade const m = decode_trade(fixed<44>(real_trade));
    EXPECT_EQ(m.header.type, MessageType::trade);
    EXPECT_EQ(m.header.locate, Locate{0x0acc});                  // 2764
    EXPECT_EQ(m.header.tracking, Tracking{0x0002});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0d18'f890'10b2});  // 14,400,900,567,218
    EXPECT_EQ(m.order_reference, OrderReference{0x0000});        // always 0 since 2010
    EXPECT_EQ(m.buy_sell, BuySell::buy);                         // always 'B' since 2014
    EXPECT_EQ(m.shares, Shares{0x000a});                         // 10
    EXPECT_EQ(m.stock, StockSymbol{0x4643'454c'2020'2020});      // "FCEL    "
    EXPECT_EQ(m.price, Price{0x0000'3390});                      // 13,200
    EXPECT_EQ(m.match_number, MatchNumber{0x4584});              // 17796
}

TEST(ParserTrade, EveryByteIsItsOffset) {
    Bytes msg(44);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    Trade const m = decode_trade(fixed<44>(msg));
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.order_reference, OrderReference{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.buy_sell, BuySell{0x13});
    EXPECT_EQ(m.shares, Shares{0x1415'1617});
    EXPECT_EQ(m.stock, StockSymbol{0x1819'1a1b'1c1d'1e1f});
    EXPECT_EQ(m.price, Price{0x2021'2223});
    EXPECT_EQ(m.match_number, MatchNumber{0x2425'2627'2829'2a2b});
}

// --- 'Q' Cross Trade ------------------------------------------------------------------

TEST(ParserCrossTrade, DecodesRealMessage) {
    ASSERT_EQ(real_cross_trade.size(), 40u);
    CrossTrade const m = decode_cross_trade(fixed<40>(real_cross_trade));
    EXPECT_EQ(m.header.type, MessageType::cross_trade);
    EXPECT_EQ(m.header.locate, Locate{0x000d});                  // 13
    EXPECT_EQ(m.header.tracking, Tracking{0x0015});              // 21
    EXPECT_EQ(m.header.timestamp, Timestamp{0x3463'27bd'a11f});  // 57,600,473,145,631
    EXPECT_EQ(m.shares, CrossShares{0x0014'5f89});               // 1,335,177
    EXPECT_EQ(m.stock, StockSymbol{0x4141'504c'2020'2020});      // "AAPL    "
    EXPECT_EQ(m.cross_price, Price{0x002c'7b80});                // 2,915,200
    EXPECT_EQ(m.match_number, MatchNumber{0x006f'0278});         // 7,275,128
    EXPECT_EQ(m.cross_type, CrossType::closing);
}

TEST(ParserCrossTrade, EveryByteIsItsOffset) {
    Bytes msg(40);
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(i);
    }
    CrossTrade const m = decode_cross_trade(fixed<40>(msg));
    EXPECT_EQ(m.header.locate, Locate{0x0102});
    EXPECT_EQ(m.header.tracking, Tracking{0x0304});
    EXPECT_EQ(m.header.timestamp, Timestamp{0x0506'0708'090a});
    EXPECT_EQ(m.shares, CrossShares{0x0b0c'0d0e'0f10'1112});
    EXPECT_EQ(m.stock, StockSymbol{0x1314'1516'1718'191a});
    EXPECT_EQ(m.cross_price, Price{0x1b1c'1d1e});
    EXPECT_EQ(m.match_number, MatchNumber{0x1f20'2122'2324'2526});
    EXPECT_EQ(m.cross_type, CrossType{0x27});
}

// --- parse(): dispatch, bad lengths, unknown types ------------------------------------

// Records every handler call as a short string ("add_order", "malformed A 35", ...) and keeps
// the decoded messages.
struct Recorder {
    std::vector<std::string> calls;
    std::vector<AddOrder> add_orders;
    std::vector<StockDirectory> stock_directories;
    std::vector<AddOrderWithMPID> add_orders_with_mpid;
    std::vector<OrderExecuted> orders_executed;
    std::vector<OrderExecutedWithPrice> orders_executed_with_price;
    std::vector<OrderCancel> order_cancels;
    std::vector<OrderDelete> order_deletes;
    std::vector<OrderReplace> order_replaces;
    std::vector<SystemEvent> system_events;
    std::vector<StockTradingAction> stock_trading_actions;
    std::vector<Trade> trades;
    std::vector<CrossTrade> cross_trades;

    static std::string describe(char const* what, MessageType type, std::size_t size) {
        return std::string{what} + ' ' + static_cast<char>(std::to_underlying(type)) + ' ' +
               std::to_string(size);
    }
    void on_add_order(AddOrder const& m) {
        calls.emplace_back("add_order");
        add_orders.push_back(m);
    }
    void on_stock_directory(StockDirectory const& m) {
        calls.emplace_back("stock_directory");
        stock_directories.push_back(m);
    }
    void on_add_order_with_mpid(AddOrderWithMPID const& m) {
        calls.emplace_back("add_order_with_mpid");
        add_orders_with_mpid.push_back(m);
    }
    void on_order_executed(OrderExecuted const& m) {
        calls.emplace_back("order_executed");
        orders_executed.push_back(m);
    }
    void on_order_executed_with_price(OrderExecutedWithPrice const& m) {
        calls.emplace_back("order_executed_with_price");
        orders_executed_with_price.push_back(m);
    }
    void on_order_cancel(OrderCancel const& m) {
        calls.emplace_back("order_cancel");
        order_cancels.push_back(m);
    }
    void on_order_delete(OrderDelete const& m) {
        calls.emplace_back("order_delete");
        order_deletes.push_back(m);
    }
    void on_order_replace(OrderReplace const& m) {
        calls.emplace_back("order_replace");
        order_replaces.push_back(m);
    }
    void on_system_event(SystemEvent const& m) {
        calls.emplace_back("system_event");
        system_events.push_back(m);
    }
    void on_stock_trading_action(StockTradingAction const& m) {
        calls.emplace_back("stock_trading_action");
        stock_trading_actions.push_back(m);
    }
    void on_trade(Trade const& m) {
        calls.emplace_back("trade");
        trades.push_back(m);
    }
    void on_cross_trade(CrossTrade const& m) {
        calls.emplace_back("cross_trade");
        cross_trades.push_back(m);
    }
    void on_other(MessageType type, std::span<std::byte const> msg) {
        calls.push_back(describe("other", type, msg.size()));
    }
    void on_malformed(MessageType type, std::span<std::byte const> msg) {
        calls.push_back(describe("malformed", type, msg.size()));
    }
    void on_unknown(MessageType type, std::span<std::byte const> msg) {
        calls.push_back(describe("unknown", type, msg.size()));
    }
};

// `msg` with one byte removed from the end, or one zero byte added.
Bytes shorter(Bytes msg) {
    msg.pop_back();
    msg.shrink_to_fit();
    return msg;
}
Bytes longer(Bytes msg) {
    msg.push_back(std::byte{0x00});
    msg.shrink_to_fit();
    return msg;
}

TEST(ParserParse, EachTypeReachesItsMethod) {
    Recorder r;
    parse(real_add_order, r);
    parse(real_stock_directory, r);
    parse(real_add_order_with_mpid, r);
    parse(real_order_executed, r);
    parse(real_order_executed_with_price, r);
    parse(real_order_cancel, r);
    parse(real_order_delete, r);
    parse(real_order_replace, r);
    parse(real_system_event, r);
    parse(real_stock_trading_action, r);
    parse(real_trade, r);
    parse(real_cross_trade, r);
    parse(noii_message(), r);
    EXPECT_EQ(r.calls, (std::vector<std::string>{"add_order", "stock_directory",
                                                  "add_order_with_mpid", "order_executed",
                                                  "order_executed_with_price",
                                                  "order_cancel", "order_delete",
                                                  "order_replace", "system_event",
                                                  "stock_trading_action", "trade",
                                                  "cross_trade", "other I 50"}));
    ASSERT_EQ(r.add_orders.size(), 1u);
    EXPECT_EQ(r.add_orders[0].order_reference, OrderReference{0x22b1});  // 8881
    ASSERT_EQ(r.stock_directories.size(), 1u);
    EXPECT_EQ(r.stock_directories[0].stock, StockSymbol{0x4141'504c'2020'2020});  // "AAPL    "
    ASSERT_EQ(r.add_orders_with_mpid.size(), 1u);
    EXPECT_EQ(r.add_orders_with_mpid[0].attribution, Attribution{0x4c45'484d});  // "LEHM"
    ASSERT_EQ(r.orders_executed.size(), 1u);
    EXPECT_EQ(r.orders_executed[0].match_number, MatchNumber{0x457f});  // 17791
    ASSERT_EQ(r.orders_executed_with_price.size(), 1u);
    EXPECT_EQ(r.orders_executed_with_price[0].execution_price, Price{0x0000'a348});  // 41,800
    ASSERT_EQ(r.order_cancels.size(), 1u);
    EXPECT_EQ(r.order_cancels[0].cancelled_shares, Shares{0x01f4});  // 500
    ASSERT_EQ(r.order_deletes.size(), 1u);
    EXPECT_EQ(r.order_deletes[0].order_reference, OrderReference{0x22b1});  // 8881
    ASSERT_EQ(r.order_replaces.size(), 1u);
    EXPECT_EQ(r.order_replaces[0].new_order_reference, OrderReference{0x34be});  // 13502
    ASSERT_EQ(r.system_events.size(), 1u);
    EXPECT_EQ(r.system_events[0].event_code, EventCode::start_of_market_hours);
    ASSERT_EQ(r.stock_trading_actions.size(), 1u);
    EXPECT_EQ(r.stock_trading_actions[0].trading_state, TradingState::halted);
    ASSERT_EQ(r.trades.size(), 1u);
    EXPECT_EQ(r.trades[0].match_number, MatchNumber{0x4584});  // 17796
    ASSERT_EQ(r.cross_trades.size(), 1u);
    EXPECT_EQ(r.cross_trades[0].cross_price, Price{0x002c'7b80});  // 2,915,200
}

// A known type with one byte less or one byte more is malformed and is not decoded.
TEST(ParserParse, WrongLengthIsMalformed) {
    Recorder r;
    parse(shorter(real_add_order), r);
    parse(longer(real_add_order), r);
    parse(shorter(real_stock_directory), r);
    parse(longer(real_stock_directory), r);
    parse(shorter(real_add_order_with_mpid), r);
    parse(longer(real_add_order_with_mpid), r);
    parse(shorter(real_order_executed), r);
    parse(longer(real_order_executed), r);
    parse(shorter(real_order_executed_with_price), r);
    parse(longer(real_order_executed_with_price), r);
    parse(shorter(real_order_cancel), r);
    parse(longer(real_order_cancel), r);
    parse(shorter(real_order_delete), r);
    parse(longer(real_order_delete), r);
    parse(shorter(real_order_replace), r);
    parse(longer(real_order_replace), r);
    parse(shorter(real_system_event), r);
    parse(longer(real_system_event), r);
    parse(shorter(real_stock_trading_action), r);
    parse(longer(real_stock_trading_action), r);
    parse(shorter(real_trade), r);
    parse(longer(real_trade), r);
    parse(shorter(real_cross_trade), r);
    parse(longer(real_cross_trade), r);
    parse(shorter(noii_message()), r);
    parse(bytes({'A'}), r);  // the type byte alone
    EXPECT_EQ(r.calls, (std::vector<std::string>{"malformed A 35", "malformed A 37",
                                                  "malformed R 38", "malformed R 40",
                                                  "malformed F 39", "malformed F 41",
                                                  "malformed E 30", "malformed E 32",
                                                  "malformed C 35", "malformed C 37",
                                                  "malformed X 22", "malformed X 24",
                                                  "malformed D 18", "malformed D 20",
                                                  "malformed U 34", "malformed U 36",
                                                  "malformed S 11", "malformed S 13",
                                                  "malformed H 24", "malformed H 26",
                                                  "malformed P 43", "malformed P 45",
                                                  "malformed Q 39", "malformed Q 41",
                                                  "malformed I 49",
                                                  "malformed A 1"}));
    EXPECT_TRUE(r.add_orders.empty());
    EXPECT_TRUE(r.stock_directories.empty());
    EXPECT_TRUE(r.add_orders_with_mpid.empty());
    EXPECT_TRUE(r.orders_executed.empty());
    EXPECT_TRUE(r.orders_executed_with_price.empty());
    EXPECT_TRUE(r.order_cancels.empty());
    EXPECT_TRUE(r.order_deletes.empty());
    EXPECT_TRUE(r.order_replaces.empty());
    EXPECT_TRUE(r.system_events.empty());
    EXPECT_TRUE(r.stock_trading_actions.empty());
    EXPECT_TRUE(r.trades.empty());
    EXPECT_TRUE(r.cross_trades.empty());
}

// 'Z' is not an ITCH 5.0 type. Through the framer: the unknown message is reported and the
// next one is still decoded, because the length prefix says where it ends.
TEST(ParserParse, UnknownTypeIsReportedAndNextIsDecoded) {
    Bytes stream = bytes({0x00, 0x03, 'Z', 0x01, 0x02, 0x00, 0x24});
    stream.insert(stream.end(), real_add_order.begin(), real_add_order.end());
    stream.shrink_to_fit();
    Recorder r;
    for (auto const msg : itch::framer::messages(stream)) {
        parse(msg, r);
    }
    EXPECT_EQ(r.calls, (std::vector<std::string>{"unknown Z 3", "add_order"}));
    ASSERT_EQ(r.add_orders.size(), 1u);
    EXPECT_EQ(r.add_orders[0].order_reference, OrderReference{0x22b1});  // 8881
}

TEST(ParserParseDeathTest, EmptyMessageAsserts) {
#ifdef NDEBUG
    GTEST_SKIP() << "This test is only valid in debug builds";
#endif
    Recorder r;
    EXPECT_DEATH(parse(std::span<std::byte const>{}, r), "non-empty");
}

} // namespace
