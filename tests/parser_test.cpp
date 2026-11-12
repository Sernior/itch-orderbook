#include "itch/parser.hpp"

#include <cstddef>
#include <initializer_list>
#include <span>
#include <vector>

#include <gtest/gtest.h>

namespace {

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

// Still to write (handoff_parser.md, section 3): wrong length (one byte more, one less) ->
// on_malformed, unknown type -> on_unknown and the next message still decoded, dispatch per
// type.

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

} // namespace
