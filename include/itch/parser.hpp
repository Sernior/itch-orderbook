// Parser for ITCH 5.0 messages: one message from the framer -> one handler call.
//
// Sans-I/O: parse() takes the bytes of one message, starting at the type byte, and reads
// nothing else. Integer fields are read at the spec offsets with read_be.
//
// Bad data (data from outside: always checked, also in Release):
// - known type with the wrong length -> handler.on_malformed(...)
// - unknown type -> handler.on_unknown(...); the spec says new types may be added.
//
// Design, measurements and dropped ideas: docs/parser.md.
#pragma once

#include "itch/messages.hpp"
#include "itch/wire.hpp"

#include <cassert>
#include <cstddef>
#include <span>
#include <utility>

namespace itch::parser {

// A handler for parse(): on_<type>(decoded struct) for each decoded type, and on_other,
// on_malformed, on_unknown(type, msg). The arguments are written with std::declval as parse()
// passes them: each struct as a temporary, the type as a const lvalue, the message as an lvalue.
template <typename Handler>
concept MessageHandler = requires(Handler& handler) {
    handler.on_add_order(std::declval<AddOrder>());
    handler.on_stock_directory(std::declval<StockDirectory>());
    handler.on_add_order_with_mpid(std::declval<AddOrderWithMPID>());
    handler.on_order_executed(std::declval<OrderExecuted>());
    handler.on_order_executed_with_price(std::declval<OrderExecutedWithPrice>());
    handler.on_order_cancel(std::declval<OrderCancel>());
    handler.on_order_delete(std::declval<OrderDelete>());
    handler.on_order_replace(std::declval<OrderReplace>());
    handler.on_system_event(std::declval<SystemEvent>());
    handler.on_stock_trading_action(std::declval<StockTradingAction>());
    handler.on_trade(std::declval<Trade>());
    handler.on_cross_trade(std::declval<CrossTrade>());
    handler.on_other(std::declval<MessageType const&>(),
                     std::declval<std::span<std::byte const>&>());
    handler.on_malformed(std::declval<MessageType const&>(),
                         std::declval<std::span<std::byte const>&>());
    handler.on_unknown(std::declval<MessageType const&>(),
                       std::declval<std::span<std::byte const>&>());
};

// --- Dispatch -----------------------------------------------------------------------

// Decodes one message and calls the handler:
// - on_<type>(decoded struct) for a known type of the right length;
// - on_malformed(type, msg) for a known type of the wrong length;
// - on_other(type, msg) for a type of the spec that is not decoded, of the right length;
// - on_unknown(type, msg) for a type the spec does not define.
// `msg` is one whole message, never empty (the framer guarantees it).
template <typename Handler>
requires MessageHandler<Handler>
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
