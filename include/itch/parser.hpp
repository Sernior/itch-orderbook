// Parser for ITCH 5.0 messages: one message from the framer -> one handler call.
//
// Sans-I/O: parse() takes the bytes of one message, starting at the type byte, and reads
// nothing else. Integer fields are read at the spec offsets with read_be.
//
// Bad data (data from outside: always checked, also in Release):
// - known type with the wrong length -> handler.on_malformed(...)
// - unknown type -> handler.on_unknown(...); the spec says new types may be added.
#pragma once

#include "itch/wire.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace itch::parser {

// --- Strong types -------------------------------------------------------------------
// Each comment gives the field's type and length in the spec. Integer: unsigned, big-endian.
// Alpha: ASCII, left-aligned, padded with spaces on the right. Price (4): Integer with 4
// implied decimal places.

enum class MessageType : std::uint8_t { // Alpha (1) type code, the first byte of every message
    system_event = 'S',
    stock_directory = 'R',
    stock_trading_action = 'H',
    reg_sho_restriction = 'Y',
    market_participant_position = 'L',
    mwcb_decline_level = 'V',
    mwcb_status = 'W',
    ipo_quoting_period_update = 'K',
    luld_auction_collar = 'J',
    operational_halt = 'h',
    add_order = 'A',
    add_order_with_mpid = 'F',
    order_executed = 'E',
    order_executed_with_price = 'C',
    order_cancel = 'X',
    order_delete = 'D',
    order_replace = 'U',
    trade = 'P',
    cross_trade = 'Q',
    broken_trade = 'B',
    noii = 'I',
    rpii = 'N',
    dlcr_price_discovery = 'O',
};

enum class Locate : std::uint16_t {}; // Integer (2): stock locate code
enum class Tracking : std::uint16_t {}; // Integer (2): tracking number
enum class Timestamp : std::uint64_t {}; // Integer (6): nanoseconds since midnight

enum class OrderReference : std::uint64_t {}; // Integer (8): order reference number
enum class BuySell : std::uint8_t { // Alpha (1): Buy/Sell indicator
    buy = 'B',
    sell = 'S',
};
enum class Shares : std::uint32_t {}; // Integer (4): number of shares
enum class StockSymbol : std::uint64_t {}; // Alpha (8): stock symbol
enum class Price : std::uint32_t {}; // Price (4), 4 bytes: price in 1/10000ths
enum class MarketCategory : std::uint8_t {}; // Alpha (1): market category
enum class FinancialStatus : std::uint8_t {}; // Alpha (1): financial status indicator
enum class RoundLotSize : std::uint32_t {}; // Integer (4): round lot size
enum class RoundLotsOnly : std::uint8_t {}; // Alpha (1): round lots only indicator
enum class IssueClassification : std::uint8_t {}; // Alpha (1): issue classification
enum class IssueSubType : std::uint16_t {}; // Alpha (2): issue sub-type
enum class Authenticity : std::uint8_t {}; // Alpha (1): authenticity indicator
enum class ShortSaleThreshold : std::uint8_t {}; // Alpha (1): short sale threshold indicator
enum class IPOFlag : std::uint8_t {}; // Alpha (1): IPO flag
enum class LULDTier : std::uint8_t {}; // Alpha (1): LULD reference price tier
enum class ETPFlag : std::uint8_t {}; // Alpha (1): ETP flag
enum class ETPLeverageFactor : std::uint32_t {}; // Integer (4): ETP leverage factor
enum class InverseIndicator : std::uint8_t {}; // Alpha (1): inverse indicator
enum class Attribution : std::uint32_t {}; // Alpha (4): MPID
enum class MatchNumber : std::uint64_t {}; // Integer (8): match number
enum class Printable : std::uint8_t { // Alpha (1): printable indicator
    yes = 'Y',
    no = 'N',
};
enum class EventCode : std::uint8_t { // Alpha (1): system event code
    start_of_messages = 'O',
    start_of_system_hours = 'S',
    start_of_market_hours = 'Q',
    end_of_market_hours = 'M',
    end_of_system_hours = 'E',
    end_of_messages = 'C',
};
enum class TradingState : std::uint8_t { // Alpha (1): trading state of a stock
    halted = 'H',
    paused = 'P',
    quotation_only = 'Q',
    trading = 'T',
};
enum class TradingActionReason : std::uint32_t {}; // Alpha (4): trading action reason
enum class CrossShares : std::uint64_t {}; // Integer (8): shares matched in a cross
enum class CrossType : std::uint8_t { // Alpha (1): Nasdaq cross session
    opening = 'O',
    closing = 'C',
    ipo_or_halted = 'H',
};

// --- Common header: the first 11 bytes of every message -----------------------------
// type 0 (1), stock locate 1 (2), tracking number 3 (2), timestamp 5 (6)
struct Header {
    MessageType type;
    Locate locate;
    Tracking tracking;
    Timestamp timestamp;
};

inline constexpr std::size_t header_size = 11;

[[nodiscard]] inline Header decode_header(std::span<std::byte const, header_size> bytes) noexcept {
    return Header{.type = read_be<MessageType>(bytes.subspan<0, 1>()),
                  .locate = read_be<Locate>(bytes.subspan<1, 2>()),
                  .tracking = read_be<Tracking>(bytes.subspan<3, 2>()),
                  .timestamp = Timestamp{read_be<std::uint64_t>(bytes.subspan<3, 8>())
                                         & 0xFFFF'FFFF'FFFF}}; // Timestamp is 6 bytes
}

// --- 'A' Add Order, 36 bytes --------------------------------------------------------
// order reference 11 (8), buy/sell 19 (1), shares 20 (4), stock 24 (8), price 32 (4)
struct AddOrder {
    Header header;
    OrderReference order_reference;
    BuySell buy_sell;
    Shares shares;
    StockSymbol stock;
    Price price;
};

inline constexpr std::size_t add_order_size = 36;

[[nodiscard]] inline AddOrder decode_add_order(
    std::span<std::byte const, add_order_size> bytes) noexcept {
    return AddOrder{.header = decode_header(bytes.subspan<0, 11>()),
                    .order_reference = read_be<OrderReference>(bytes.subspan<11, 8>()),
                    .buy_sell = read_be<BuySell>(bytes.subspan<19, 1>()),
                    .shares = read_be<Shares>(bytes.subspan<20, 4>()),
                    .stock = read_be<StockSymbol>(bytes.subspan<24, 8>()),
                    .price = read_be<Price>(bytes.subspan<32, 4>())};
}

// --- 'R' Stock Directory, 39 bytes --------------------------------------------------
// stock 11 (8), market category 19 (1), financial status 20 (1), round lot size 21 (4),
// round lots only 25 (1), issue classification 26 (1), issue sub-type 27 (2),
// authenticity 29 (1), short sale threshold 30 (1), IPO flag 31 (1), LULD tier 32 (1),
// ETP flag 33 (1), ETP leverage factor 34 (4), inverse indicator 38 (1)
struct StockDirectory {
    Header header;
    StockSymbol stock;
    MarketCategory market_category;
    FinancialStatus financial_status;
    RoundLotSize round_lot_size;
    RoundLotsOnly round_lots_only;
    IssueClassification issue_classification;
    IssueSubType issue_sub_type;
    Authenticity authenticity;
    ShortSaleThreshold short_sale_threshold;
    IPOFlag ipo_flag;
    LULDTier luld_tier;
    ETPFlag etp_flag;
    ETPLeverageFactor etp_leverage_factor;
    InverseIndicator inverse_indicator;
};

inline constexpr std::size_t stock_directory_size = 39;

[[nodiscard]] inline StockDirectory decode_stock_directory(
    std::span<std::byte const, stock_directory_size> bytes) noexcept {
    return StockDirectory{.header = decode_header(bytes.subspan<0, 11>()),
                          .stock = read_be<StockSymbol>(bytes.subspan<11, 8>()),
                          .market_category = read_be<MarketCategory>(bytes.subspan<19, 1>()),
                          .financial_status = read_be<FinancialStatus>(bytes.subspan<20, 1>()),
                          .round_lot_size = read_be<RoundLotSize>(bytes.subspan<21, 4>()),
                          .round_lots_only = read_be<RoundLotsOnly>(bytes.subspan<25, 1>()),
                          .issue_classification =
                              read_be<IssueClassification>(bytes.subspan<26, 1>()),
                          .issue_sub_type = read_be<IssueSubType>(bytes.subspan<27, 2>()),
                          .authenticity = read_be<Authenticity>(bytes.subspan<29, 1>()),
                          .short_sale_threshold =
                              read_be<ShortSaleThreshold>(bytes.subspan<30, 1>()),
                          .ipo_flag = read_be<IPOFlag>(bytes.subspan<31, 1>()),
                          .luld_tier = read_be<LULDTier>(bytes.subspan<32, 1>()),
                          .etp_flag = read_be<ETPFlag>(bytes.subspan<33, 1>()),
                          .etp_leverage_factor =
                              read_be<ETPLeverageFactor>(bytes.subspan<34, 4>()),
                          .inverse_indicator =
                              read_be<InverseIndicator>(bytes.subspan<38, 1>())};
}

// --- 'F' Add Order with MPID, 40 bytes ----------------------------------------------
// order reference 11 (8), buy/sell 19 (1), shares 20 (4), stock 24 (8), price 32 (4),
// attribution 36 (4)
struct AddOrderWithMPID : AddOrder {
    Attribution attribution;
};

inline constexpr std::size_t add_order_with_mpid_size = 40;


[[nodiscard]] inline AddOrderWithMPID decode_add_order_with_mpid(
    std::span<std::byte const, add_order_with_mpid_size> bytes) noexcept {
    return AddOrderWithMPID{decode_add_order(bytes.first<add_order_size>()),
                            read_be<Attribution>(bytes.subspan<36, 4>())};
}

// --- 'E' Order Executed, 31 bytes ---------------------------------------------------
// order reference 11 (8), executed shares 19 (4), match number 23 (8)
struct OrderExecuted {
    Header header;
    OrderReference order_reference;
    Shares executed_shares;
    MatchNumber match_number;
};

inline constexpr std::size_t order_executed_size = 31;

[[nodiscard]] inline OrderExecuted decode_order_executed(
    std::span<std::byte const, order_executed_size> bytes) noexcept {
    return OrderExecuted{.header = decode_header(bytes.subspan<0, 11>()),
                         .order_reference = read_be<OrderReference>(bytes.subspan<11, 8>()),
                         .executed_shares = read_be<Shares>(bytes.subspan<19, 4>()),
                         .match_number = read_be<MatchNumber>(bytes.subspan<23, 8>())};
}

// --- 'C' Order Executed with Price, 36 bytes ----------------------------------------
// as 'E' (order reference 11 (8), executed shares 19 (4), match number 23 (8)), then
// printable 31 (1), execution price 32 (4)
struct OrderExecutedWithPrice : OrderExecuted {
    Printable printable;
    Price execution_price;
};

inline constexpr std::size_t order_executed_with_price_size = 36;

[[nodiscard]] inline OrderExecutedWithPrice decode_order_executed_with_price(
    std::span<std::byte const, order_executed_with_price_size> bytes) noexcept {
    return OrderExecutedWithPrice{decode_order_executed(bytes.first<order_executed_size>()),
                                  read_be<Printable>(bytes.subspan<31, 1>()),
                                  read_be<Price>(bytes.subspan<32, 4>())};
}

// --- 'X' Order Cancel, 23 bytes -----------------------------------------------------
// order reference 11 (8), cancelled shares 19 (4)
struct OrderCancel {
    Header header;
    OrderReference order_reference;
    Shares cancelled_shares;
};

inline constexpr std::size_t order_cancel_size = 23;

[[nodiscard]] inline OrderCancel decode_order_cancel(
    std::span<std::byte const, order_cancel_size> bytes) noexcept {
    return OrderCancel{.header = decode_header(bytes.subspan<0, 11>()),
                       .order_reference = read_be<OrderReference>(bytes.subspan<11, 8>()),
                       .cancelled_shares = read_be<Shares>(bytes.subspan<19, 4>())};
}

// --- 'D' Order Delete, 19 bytes -----------------------------------------------------
// order reference 11 (8)
struct OrderDelete {
    Header header;
    OrderReference order_reference;
};

inline constexpr std::size_t order_delete_size = 19;

[[nodiscard]] inline OrderDelete decode_order_delete(
    std::span<std::byte const, order_delete_size> bytes) noexcept {
    return OrderDelete{.header = decode_header(bytes.subspan<0, 11>()),
                       .order_reference = read_be<OrderReference>(bytes.subspan<11, 8>())};
}

// --- 'U' Order Replace, 35 bytes ----------------------------------------------------
// original order reference 11 (8), new order reference 19 (8), shares 27 (4), price 31 (4)
struct OrderReplace {
    Header header;
    OrderReference original_order_reference;
    OrderReference new_order_reference;
    Shares shares;
    Price price;
};

inline constexpr std::size_t order_replace_size = 35;

// The two order references have the same type: the designated initializers keep them apart.
[[nodiscard]] inline OrderReplace decode_order_replace(
    std::span<std::byte const, order_replace_size> bytes) noexcept {
    return OrderReplace{
        .header = decode_header(bytes.subspan<0, 11>()),
        .original_order_reference = read_be<OrderReference>(bytes.subspan<11, 8>()),
        .new_order_reference = read_be<OrderReference>(bytes.subspan<19, 8>()),
        .shares = read_be<Shares>(bytes.subspan<27, 4>()),
        .price = read_be<Price>(bytes.subspan<31, 4>())};
}

// --- 'S' System Event, 12 bytes -----------------------------------------------------
// event code 11 (1)
struct SystemEvent {
    Header header;
    EventCode event_code;
};

inline constexpr std::size_t system_event_size = 12;

[[nodiscard]] inline SystemEvent decode_system_event(
    std::span<std::byte const, system_event_size> bytes) noexcept {
    return SystemEvent{.header = decode_header(bytes.subspan<0, 11>()),
                       .event_code = read_be<EventCode>(bytes.subspan<11, 1>())};
}

// --- 'H' Stock Trading Action, 25 bytes ---------------------------------------------
// stock 11 (8), trading state 19 (1), reserved 20 (1, not decoded), reason 21 (4)
struct StockTradingAction {
    Header header;
    StockSymbol stock;
    TradingState trading_state;
    TradingActionReason reason;
};

inline constexpr std::size_t stock_trading_action_size = 25;

[[nodiscard]] inline StockTradingAction decode_stock_trading_action(
    std::span<std::byte const, stock_trading_action_size> bytes) noexcept {
    return StockTradingAction{
        .header = decode_header(bytes.subspan<0, 11>()),
        .stock = read_be<StockSymbol>(bytes.subspan<11, 8>()),
        .trading_state = read_be<TradingState>(bytes.subspan<19, 1>()),
        .reason = read_be<TradingActionReason>(bytes.subspan<21, 4>())};
}

// --- 'P' Trade (non-cross), 44 bytes ------------------------------------------------
// order reference 11 (8), buy/sell 19 (1), shares 20 (4), stock 24 (8), price 32 (4),
// match number 36 (8). A match of a non-displayed order: it does not touch the book, so it
// does not derive from AddOrder although the first fields are the same. Since 2010 the order
// reference is always 0, since 2014 buy/sell is always 'B'.
struct Trade {
    Header header;
    OrderReference order_reference;
    BuySell buy_sell;
    Shares shares;
    StockSymbol stock;
    Price price;
    MatchNumber match_number;
};

inline constexpr std::size_t trade_size = 44;

[[nodiscard]] inline Trade decode_trade(std::span<std::byte const, trade_size> bytes) noexcept {
    return Trade{.header = decode_header(bytes.subspan<0, 11>()),
                 .order_reference = read_be<OrderReference>(bytes.subspan<11, 8>()),
                 .buy_sell = read_be<BuySell>(bytes.subspan<19, 1>()),
                 .shares = read_be<Shares>(bytes.subspan<20, 4>()),
                 .stock = read_be<StockSymbol>(bytes.subspan<24, 8>()),
                 .price = read_be<Price>(bytes.subspan<32, 4>()),
                 .match_number = read_be<MatchNumber>(bytes.subspan<36, 8>())};
}

// --- 'Q' Cross Trade, 40 bytes ------------------------------------------------------
// shares 11 (8), stock 19 (8), cross price 27 (4), match number 31 (8), cross type 39 (1)
struct CrossTrade {
    Header header;
    CrossShares shares;
    StockSymbol stock;
    Price cross_price;
    MatchNumber match_number;
    CrossType cross_type;
};

inline constexpr std::size_t cross_trade_size = 40;

[[nodiscard]] inline CrossTrade decode_cross_trade(
    std::span<std::byte const, cross_trade_size> bytes) noexcept {
    return CrossTrade{.header = decode_header(bytes.subspan<0, 11>()),
                      .shares = read_be<CrossShares>(bytes.subspan<11, 8>()),
                      .stock = read_be<StockSymbol>(bytes.subspan<19, 8>()),
                      .cross_price = read_be<Price>(bytes.subspan<27, 4>()),
                      .match_number = read_be<MatchNumber>(bytes.subspan<31, 8>()),
                      .cross_type = read_be<CrossType>(bytes.subspan<39, 1>())};
}

// --- Types recognised but not decoded -----------------------------------------------
// Their length from the spec, or 0 for a type the spec does not define.
[[nodiscard]] constexpr std::size_t other_message_size(MessageType type) noexcept {
    switch (type) {
        case MessageType::reg_sho_restriction: return 20;
        case MessageType::market_participant_position: return 26;
        case MessageType::mwcb_decline_level: return 35;
        case MessageType::mwcb_status: return 12;
        case MessageType::ipo_quoting_period_update: return 28;
        case MessageType::luld_auction_collar: return 35;
        case MessageType::operational_halt: return 21;
        case MessageType::broken_trade: return 19;
        case MessageType::noii: return 50;
        case MessageType::rpii: return 20;
        case MessageType::dlcr_price_discovery: return 48;
        default: return 0;
    }
}

// --- Dispatch -----------------------------------------------------------------------

// Decodes one message and calls the handler:
// - on_<type>(decoded struct) for a known type of the right length;
// - on_malformed(type, msg) for a known type of the wrong length;
// - on_other(type, msg) for a type of the spec that is not decoded, of the right length;
// - on_unknown(type, msg) for a type the spec does not define.
// `msg` is one whole message, never empty (the framer guarantees it).
template <typename Handler>
void parse(std::span<std::byte const> msg, Handler& handler) {
    assert(!msg.empty() && "framer guarantees non-empty messages");
    MessageType const type = read_be<MessageType>(msg.first<1>());
    switch (type) {
        case MessageType::add_order:
            if (msg.size() != add_order_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_add_order(decode_add_order(msg.first<add_order_size>()));
            break;
        case MessageType::stock_directory:
            if (msg.size() != stock_directory_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_stock_directory(decode_stock_directory(msg.first<stock_directory_size>()));
            break;
        case MessageType::add_order_with_mpid:
            if (msg.size() != add_order_with_mpid_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_add_order_with_mpid(decode_add_order_with_mpid(
                                           msg.first<add_order_with_mpid_size>()));
            break;
        case MessageType::order_executed:
            if (msg.size() != order_executed_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_order_executed(decode_order_executed(msg.first<order_executed_size>()));
            break;
        case MessageType::order_executed_with_price:
            if (msg.size() != order_executed_with_price_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_order_executed_with_price(
                decode_order_executed_with_price(msg.first<order_executed_with_price_size>()));
            break;
        case MessageType::order_cancel:
            if (msg.size() != order_cancel_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_order_cancel(decode_order_cancel(msg.first<order_cancel_size>()));
            break;
        case MessageType::order_delete:
            if (msg.size() != order_delete_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_order_delete(decode_order_delete(msg.first<order_delete_size>()));
            break;
        case MessageType::order_replace:
            if (msg.size() != order_replace_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_order_replace(decode_order_replace(msg.first<order_replace_size>()));
            break;
        case MessageType::system_event:
            if (msg.size() != system_event_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_system_event(decode_system_event(msg.first<system_event_size>()));
            break;
        case MessageType::stock_trading_action:
            if (msg.size() != stock_trading_action_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_stock_trading_action(
                decode_stock_trading_action(msg.first<stock_trading_action_size>()));
            break;
        case MessageType::trade:
            if (msg.size() != trade_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_trade(decode_trade(msg.first<trade_size>()));
            break;
        case MessageType::cross_trade:
            if (msg.size() != cross_trade_size) [[unlikely]] {
                handler.on_malformed(type, msg);
                return;
            }
            handler.on_cross_trade(decode_cross_trade(msg.first<cross_trade_size>()));
            break;
        default: {
            std::size_t const size = other_message_size(type);
            if (size == 0) [[unlikely]] {
                handler.on_unknown(type, msg);
            } else if (msg.size() != size) [[unlikely]] {
                handler.on_malformed(type, msg);
            } else {
                handler.on_other(type, msg);
            }
            break;
        }
    }
}

} // namespace itch::parser
