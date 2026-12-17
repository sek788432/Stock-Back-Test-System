#include "TradingResultCodec.h"

#include "Bte/Core/CanonicalJson.h"
#include "Bte/Core/Time.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <nlohmann/detail/json_ref.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

namespace bte::results::detail {
namespace {

using Json = nlohmann::json;

core::Error invalid(std::string message) {
  return core::makeError(core::ErrorCode::invalidArgument, std::move(message));
}

template <typename Enum, std::size_t Count>
std::optional<std::string_view>
enumName(const Enum value,
         const std::array<std::pair<Enum, std::string_view>, Count> &names) {
  for (const auto &[candidate, name] : names) {
    if (candidate == value) {
      return name;
    }
  }
  return std::nullopt;
}

template <typename Enum, std::size_t Count>
std::optional<Enum>
parseEnum(const std::string_view value,
          const std::array<std::pair<Enum, std::string_view>, Count> &names) {
  for (const auto &[candidate, name] : names) {
    if (name == value) {
      return candidate;
    }
  }
  return std::nullopt;
}

constexpr std::array startModes{
    std::pair{TradingStartMode::selectedDate, std::string_view{"selectedDate"}},
    std::pair{TradingStartMode::randomDayBlind,
              std::string_view{"randomDayBlind"}}};
constexpr std::array actionKinds{
    std::pair{TradingActionKind::buyShares, std::string_view{"buyShares"}},
    std::pair{TradingActionKind::buyCashPercent,
              std::string_view{"buyCashPercent"}},
    std::pair{TradingActionKind::sellShortShares,
              std::string_view{"sellShortShares"}},
    std::pair{TradingActionKind::sellShortCashPercent,
              std::string_view{"sellShortCashPercent"}},
    std::pair{TradingActionKind::cancelOrder, std::string_view{"cancelOrder"}},
    std::pair{TradingActionKind::closePosition,
              std::string_view{"closePosition"}},
    std::pair{TradingActionKind::setProtection,
              std::string_view{"setProtection"}},
    std::pair{TradingActionKind::removeProtection,
              std::string_view{"removeProtection"}},
    std::pair{TradingActionKind::endSession, std::string_view{"endSession"}}};
constexpr std::array orderRoles{
    std::pair{TradingOrderRole::entry, std::string_view{"entry"}},
    std::pair{TradingOrderRole::discretionaryExit,
              std::string_view{"discretionaryExit"}},
    std::pair{TradingOrderRole::stopLoss, std::string_view{"stopLoss"}},
    std::pair{TradingOrderRole::takeProfit, std::string_view{"takeProfit"}}};
constexpr std::array orderTypes{
    std::pair{TradingOrderType::market, std::string_view{"market"}},
    std::pair{TradingOrderType::stop, std::string_view{"stop"}},
    std::pair{TradingOrderType::limit, std::string_view{"limit"}}};
constexpr std::array orderStatuses{
    std::pair{TradingOrderStatus::working, std::string_view{"working"}},
    std::pair{TradingOrderStatus::filled, std::string_view{"filled"}},
    std::pair{TradingOrderStatus::canceled, std::string_view{"canceled"}},
    std::pair{TradingOrderStatus::rejected, std::string_view{"rejected"}}};
constexpr std::array fillReasons{
    std::pair{TradingFillReason::nextBarOpen, std::string_view{"nextBarOpen"}},
    std::pair{TradingFillReason::stopOpenGap, std::string_view{"stopOpenGap"}},
    std::pair{TradingFillReason::stopTouch, std::string_view{"stopTouch"}},
    std::pair{TradingFillReason::targetOpenGap,
              std::string_view{"targetOpenGap"}},
    std::pair{TradingFillReason::targetTouch, std::string_view{"targetTouch"}}};
constexpr std::array terminalReasons{
    std::pair{TradingTerminalReason::userEnded, std::string_view{"UserEnded"}},
    std::pair{TradingTerminalReason::dataExhausted,
              std::string_view{"DataExhausted"}},
    std::pair{TradingTerminalReason::interrupted,
              std::string_view{"Interrupted"}},
    std::pair{TradingTerminalReason::canceled, std::string_view{"Canceled"}},
    std::pair{TradingTerminalReason::failed, std::string_view{"Failed"}}};

Json optionalText(const std::optional<std::string> &value) {
  return value.has_value() ? Json(*value) : Json(nullptr);
}

Json optionalNumber(const std::optional<std::int64_t> &value) {
  return value.has_value() ? Json(std::to_string(*value)) : Json(nullptr);
}

Json optionalSide(const std::optional<OrderSide> &side) {
  if (!side.has_value()) {
    return nullptr;
  }
  switch (side.value()) {
  case OrderSide::none:
    return "none";
  case OrderSide::buy:
    return "buy";
  case OrderSide::sell:
    return "sell";
  }
  return nullptr;
}

Json encodeRecord(const TradingActionRecord &record) {
  const auto kind = enumName(record.kind, actionKinds);
  if (!kind.has_value()) {
    return nullptr;
  }
  return {
      {"actionOrdinal", record.actionOrdinal},
      {"effectiveBarIndex", record.effectiveBarIndex},
      {"kind", kind.value()},
      {"orderId", optionalText(record.orderId)},
      {"percentBasisPoints", record.percentBasisPoints.has_value()
                                 ? Json(record.percentBasisPoints.value())
                                 : Json(nullptr)},
      {"quantityShares", optionalNumber(record.quantityShares)},
      {"recordType", "action"},
      {"side", optionalSide(record.side)},
      {"sourceBarIndex", record.sourceBarIndex},
      {"stopLossNanodollars", optionalNumber(record.stopLossNanodollars)},
      {"takeProfitNanodollars", optionalNumber(record.takeProfitNanodollars)}};
}

Json encodeRecord(const TradingOrderRecord &record) {
  const auto role = enumName(record.role, orderRoles);
  const auto type = enumName(record.type, orderTypes);
  const auto status = enumName(record.status, orderStatuses);
  if (!role.has_value() || !type.has_value() || !status.has_value() ||
      (record.side != OrderSide::buy && record.side != OrderSide::sell)) {
    return nullptr;
  }
  return {{"activationBarIndex", record.activationBarIndex},
          {"ocoGroupId", optionalText(record.ocoGroupId)},
          {"orderId", record.orderId},
          {"quantityShares", optionalNumber(record.quantityShares)},
          {"reason", optionalText(record.reason)},
          {"recordType", "order"},
          {"replacesOrderId", optionalText(record.replacesOrderId)},
          {"revision", record.revision},
          {"role", std::string{role.value()}},
          {"side", record.side == OrderSide::buy ? "buy" : "sell"},
          {"status", std::string{status.value()}},
          {"type", std::string{type.value()}}};
}

Json encodeRecord(const TradingFillRecord &record) {
  const auto reason = enumName(record.reason, fillReasons);
  if (!reason.has_value() ||
      (record.side != OrderSide::buy && record.side != OrderSide::sell)) {
    return nullptr;
  }
  return {{"feeMicrodollars", std::to_string(record.feeMicrodollars)},
          {"fillId", record.fillId},
          {"notionalMicrodollars", std::to_string(record.notionalMicrodollars)},
          {"orderId", record.orderId},
          {"priceNanodollars", std::to_string(record.priceNanodollars)},
          {"quantityShares", std::to_string(record.quantityShares)},
          {"reason", std::string{reason.value()}},
          {"recordType", "fill"},
          {"side", record.side == OrderSide::buy ? "buy" : "sell"},
          {"slippageMicrodollars", std::to_string(record.slippageMicrodollars)},
          {"sourceBarIndex", record.sourceBarIndex}};
}

Json encodeRecord(const TradingPortfolioRecord &record) {
  return {
      {"cashMicrodollars", std::to_string(record.cashMicrodollars)},
      {"equityMicrodollars", std::to_string(record.equityMicrodollars)},
      {"marketValueMicrodollars",
       std::to_string(record.marketValueMicrodollars)},
      {"markPriceNanodollars", std::to_string(record.markPriceNanodollars)},
      {"openBasisMicrodollars", std::to_string(record.openBasisMicrodollars)},
      {"positionShares", std::to_string(record.positionShares)},
      {"realizedPnlMicrodollars",
       std::to_string(record.realizedPnlMicrodollars)},
      {"recordType", "portfolio"},
      {"returnPartsPerBillion", std::to_string(record.returnPartsPerBillion)},
      {"sourceBarIndex", record.sourceBarIndex},
      {"totalPnlMicrodollars", std::to_string(record.totalPnlMicrodollars)},
      {"unrealizedPnlMicrodollars",
       std::to_string(record.unrealizedPnlMicrodollars)}};
}

Json encodeRecord(const TradingWarningRecord &record) {
  return {{"code", record.code},
          {"recordType", "warning"},
          {"sourceBarIndex", record.sourceBarIndex},
          {"text", record.text}};
}

Json encodeRecord(const TradingTerminalRecord &record) {
  const auto reason = enumName(record.reason, terminalReasons);
  if (!reason.has_value()) {
    return nullptr;
  }
  return {{"finalBarIndex", record.finalBarIndex},
          {"reason", std::string{reason.value()}},
          {"recordType", "terminal"}};
}

Json encodePayload(const TradingRecordPayload &payload) {
  return std::visit([](const auto &record) { return encodeRecord(record); },
                    payload);
}

bool hasExactKeys(const Json &value,
                  const std::initializer_list<std::string_view> keys) {
  if (!value.is_object() || value.size() != keys.size()) {
    return false;
  }
  return std::ranges::all_of(
      keys, [&](const auto key) { return value.contains(key); });
}

std::optional<std::int64_t> readSignedText(const Json &value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  const auto text = value.get<std::string>();
  std::int64_t output = 0;
  const auto parsed =
      std::from_chars(text.data(), text.data() + text.size(), output);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
      std::to_string(output) != text) {
    return std::nullopt;
  }
  return output;
}

std::optional<std::uint64_t> readUnsigned(const Json &value) {
  try {
    if (value.is_number_unsigned()) {
      return value.get<std::uint64_t>();
    }
    if (value.is_number_integer()) {
      const auto signedValue = value.get<std::int64_t>();
      return signedValue < 0 ? std::nullopt
                             : std::optional<std::uint64_t>{
                                   static_cast<std::uint64_t>(signedValue)};
    }
    return std::nullopt;
  } catch (const nlohmann::json::exception &) {
    return std::nullopt;
  }
}

std::optional<OrderSide> parseSide(const Json &value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  const auto text = value.get<std::string>();
  if (text == "none") {
    return OrderSide::none;
  }
  if (text == "buy") {
    return OrderSide::buy;
  }
  if (text == "sell") {
    return OrderSide::sell;
  }
  return std::nullopt;
}

auto readIndex(const Json &value, const std::string_view key) {
  return value.contains(key) ? readUnsigned(value.at(key))
                             : std::optional<std::uint64_t>{};
}

auto readNullableInteger(const Json &value, const std::string_view key,
                         bool &valid) {
  if (!value.contains(key)) {
    valid = false;
    return std::optional<std::int64_t>{};
  }
  if (value.at(key).is_null()) {
    return std::optional<std::int64_t>{};
  }
  auto integer = readSignedText(value.at(key));
  valid = valid && integer.has_value();
  return integer;
}

auto readNullableString(const Json &value, const std::string_view key,
                        bool &valid) {
  if (!value.contains(key)) {
    valid = false;
    return std::optional<std::string>{};
  }
  if (value.at(key).is_null()) {
    return std::optional<std::string>{};
  }
  if (!value.at(key).is_string()) {
    valid = false;
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{value.at(key).get<std::string>()};
}

auto readRequiredString(const Json &value, const std::string_view key,
                        bool &valid) {
  if (!value.contains(key) || !value.at(key).is_string()) {
    valid = false;
    return std::string{};
  }
  return value.at(key).get<std::string>();
}

core::Result<TradingRecordPayload> decodeAction(const Json &value) {
  if (!hasExactKeys(value, {"actionOrdinal", "effectiveBarIndex", "kind",
                            "orderId", "percentBasisPoints", "quantityShares",
                            "recordType", "sequence", "side", "sourceBarIndex",
                            "stopLossNanodollars", "takeProfitNanodollars",
                            "timestampUnixMillis"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  bool valid = true;
  const auto ordinal = readIndex(value, "actionOrdinal");
  const auto source = readIndex(value, "sourceBarIndex");
  const auto effective = readIndex(value, "effectiveBarIndex");
  const auto kind = parseEnum<TradingActionKind>(
      value.at("kind").is_string() ? value.at("kind").get<std::string>()
                                   : std::string{},
      actionKinds);
  const auto orderId = readNullableString(value, "orderId", valid);
  const auto quantity = readNullableInteger(value, "quantityShares", valid);
  const auto stop = readNullableInteger(value, "stopLossNanodollars", valid);
  const auto target =
      readNullableInteger(value, "takeProfitNanodollars", valid);
  std::optional<std::int32_t> percent;
  if (!value.at("percentBasisPoints").is_null()) {
    const auto raw = readUnsigned(value.at("percentBasisPoints"));
    if (!raw.has_value() ||
        raw.value() > static_cast<std::uint64_t>(
                          std::numeric_limits<std::int32_t>::max())) {
      valid = false;
    } else {
      percent = static_cast<std::int32_t>(raw.value());
    }
  }
  std::optional<OrderSide> side;
  if (!value.at("side").is_null()) {
    side = parseSide(value.at("side"));
    valid = valid && side.has_value();
  }
  if (!ordinal.has_value() || !source.has_value() || !effective.has_value() ||
      !kind.has_value() || !valid) {
    return invalid("Simulated Trading action record is invalid");
  }
  return TradingRecordPayload{
      TradingActionRecord{.actionOrdinal = ordinal.value(),
                          .sourceBarIndex = source.value(),
                          .effectiveBarIndex = effective.value(),
                          .kind = kind.value(),
                          .orderId = orderId,
                          .side = side,
                          .quantityShares = quantity,
                          .percentBasisPoints = percent,
                          .stopLossNanodollars = stop,
                          .takeProfitNanodollars = target}};
}

core::Result<TradingRecordPayload> decodeOrder(const Json &value) {
  if (!hasExactKeys(value, {"activationBarIndex", "ocoGroupId", "orderId",
                            "quantityShares", "reason", "recordType",
                            "replacesOrderId", "revision", "role", "sequence",
                            "side", "status", "timestampUnixMillis", "type"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  bool valid = true;
  const auto activation = readIndex(value, "activationBarIndex");
  const auto revision = readIndex(value, "revision");
  const auto orderId = readRequiredString(value, "orderId", valid);
  const auto role = parseEnum<TradingOrderRole>(
      readRequiredString(value, "role", valid), orderRoles);
  const auto orderType = parseEnum<TradingOrderType>(
      readRequiredString(value, "type", valid), orderTypes);
  const auto status = parseEnum<TradingOrderStatus>(
      readRequiredString(value, "status", valid), orderStatuses);
  const auto side = parseSide(value.at("side"));
  const auto quantity = readNullableInteger(value, "quantityShares", valid);
  const auto group = readNullableString(value, "ocoGroupId", valid);
  const auto replaces = readNullableString(value, "replacesOrderId", valid);
  const auto reason = readNullableString(value, "reason", valid);
  if (!activation.has_value() || !revision.has_value() || orderId.empty() ||
      !role.has_value() || !orderType.has_value() || !status.has_value() ||
      !side.has_value() ||
      (*side != OrderSide::buy && *side != OrderSide::sell) || !valid) {
    return invalid("Simulated Trading order record is invalid");
  }
  return TradingRecordPayload{
      TradingOrderRecord{.orderId = orderId,
                         .revision = revision.value(),
                         .ocoGroupId = group,
                         .replacesOrderId = replaces,
                         .role = role.value(),
                         .side = side.value(),
                         .type = orderType.value(),
                         .quantityShares = quantity,
                         .activationBarIndex = activation.value(),
                         .status = status.value(),
                         .reason = reason}};
}

core::Result<TradingRecordPayload> decodeFill(const Json &value) {
  if (!hasExactKeys(value,
                    {"feeMicrodollars", "fillId", "notionalMicrodollars",
                     "orderId", "priceNanodollars", "quantityShares", "reason",
                     "recordType", "sequence", "side", "slippageMicrodollars",
                     "sourceBarIndex", "timestampUnixMillis"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  bool valid = true;
  const auto fillId = readRequiredString(value, "fillId", valid);
  const auto orderId = readRequiredString(value, "orderId", valid);
  const auto source = readIndex(value, "sourceBarIndex");
  const auto side = parseSide(value.at("side"));
  const auto quantity = readSignedText(value.at("quantityShares"));
  const auto price = readSignedText(value.at("priceNanodollars"));
  const auto notional = readSignedText(value.at("notionalMicrodollars"));
  const auto fee = readSignedText(value.at("feeMicrodollars"));
  const auto slippage = readSignedText(value.at("slippageMicrodollars"));
  const auto reason = parseEnum<TradingFillReason>(
      readRequiredString(value, "reason", valid), fillReasons);
  if (fillId.empty() || orderId.empty() || !source.has_value() ||
      !side.has_value() ||
      (*side != OrderSide::buy && *side != OrderSide::sell) ||
      !quantity.has_value() || !price.has_value() || !notional.has_value() ||
      !fee.has_value() || !slippage.has_value() || !reason.has_value() ||
      !valid) {
    return invalid("Simulated Trading fill record is invalid");
  }
  return TradingRecordPayload{
      TradingFillRecord{.fillId = fillId,
                        .orderId = orderId,
                        .sourceBarIndex = source.value(),
                        .side = side.value(),
                        .quantityShares = quantity.value(),
                        .priceNanodollars = price.value(),
                        .notionalMicrodollars = notional.value(),
                        .feeMicrodollars = fee.value(),
                        .slippageMicrodollars = slippage.value(),
                        .reason = reason.value()}};
}

core::Result<TradingRecordPayload> decodePortfolio(const Json &value) {
  if (!hasExactKeys(
          value,
          {"cashMicrodollars", "equityMicrodollars", "marketValueMicrodollars",
           "markPriceNanodollars", "openBasisMicrodollars", "positionShares",
           "realizedPnlMicrodollars", "recordType", "returnPartsPerBillion",
           "sequence", "sourceBarIndex", "timestampUnixMillis",
           "totalPnlMicrodollars", "unrealizedPnlMicrodollars"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  const auto source = readIndex(value, "sourceBarIndex");
  const auto cash = readSignedText(value.at("cashMicrodollars"));
  const auto position = readSignedText(value.at("positionShares"));
  const auto basis = readSignedText(value.at("openBasisMicrodollars"));
  const auto mark = readSignedText(value.at("markPriceNanodollars"));
  const auto marketValue = readSignedText(value.at("marketValueMicrodollars"));
  const auto equity = readSignedText(value.at("equityMicrodollars"));
  const auto realized = readSignedText(value.at("realizedPnlMicrodollars"));
  const auto unrealized = readSignedText(value.at("unrealizedPnlMicrodollars"));
  const auto total = readSignedText(value.at("totalPnlMicrodollars"));
  const auto returnValue = readSignedText(value.at("returnPartsPerBillion"));
  if (!source.has_value() || !cash.has_value() || !position.has_value() ||
      !basis.has_value() || !mark.has_value() || !marketValue.has_value() ||
      !equity.has_value() || !realized.has_value() || !unrealized.has_value() ||
      !total.has_value() || !returnValue.has_value()) {
    return invalid("Simulated Trading portfolio record is invalid");
  }
  return TradingRecordPayload{
      TradingPortfolioRecord{.sourceBarIndex = source.value(),
                             .cashMicrodollars = cash.value(),
                             .positionShares = position.value(),
                             .openBasisMicrodollars = basis.value(),
                             .markPriceNanodollars = mark.value(),
                             .marketValueMicrodollars = marketValue.value(),
                             .equityMicrodollars = equity.value(),
                             .realizedPnlMicrodollars = realized.value(),
                             .unrealizedPnlMicrodollars = unrealized.value(),
                             .totalPnlMicrodollars = total.value(),
                             .returnPartsPerBillion = returnValue.value()}};
}

core::Result<TradingRecordPayload> decodeWarning(const Json &value) {
  if (!hasExactKeys(value, {"code", "recordType", "sequence", "sourceBarIndex",
                            "text", "timestampUnixMillis"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  bool valid = true;
  const auto source = readIndex(value, "sourceBarIndex");
  const auto code = readRequiredString(value, "code", valid);
  const auto text = readRequiredString(value, "text", valid);
  if (!source.has_value() || code.empty() || text.empty() || !valid) {
    return invalid("Simulated Trading warning record is invalid");
  }
  return TradingRecordPayload{TradingWarningRecord{
      .sourceBarIndex = source.value(), .code = code, .text = text}};
}

core::Result<TradingRecordPayload> decodeTerminal(const Json &value) {
  if (!hasExactKeys(value, {"finalBarIndex", "reason", "recordType", "sequence",
                            "timestampUnixMillis"})) {
    return invalid("Simulated Trading record type or fields are unsupported");
  }
  bool valid = true;
  const auto finalBar = readIndex(value, "finalBarIndex");
  const auto reason = parseEnum<TradingTerminalReason>(
      readRequiredString(value, "reason", valid), terminalReasons);
  if (!finalBar.has_value() || !reason.has_value() || !valid) {
    return invalid("Simulated Trading terminal record is invalid");
  }
  return TradingRecordPayload{TradingTerminalRecord{
      .reason = reason.value(), .finalBarIndex = finalBar.value()}};
}

core::Result<TradingRecordPayload> decodePayload(const Json &value,
                                                 const std::string &type) {
  if (type == "action") {
    return decodeAction(value);
  }
  if (type == "order") {
    return decodeOrder(value);
  }
  if (type == "fill") {
    return decodeFill(value);
  }
  if (type == "portfolio") {
    return decodePortfolio(value);
  }
  if (type == "warning") {
    return decodeWarning(value);
  }
  if (type == "terminal") {
    return decodeTerminal(value);
  }
  return invalid("Simulated Trading record type or fields are unsupported");
}

} // namespace

core::Result<std::string>
serializeTradingDescriptor(const TradingDescriptor &descriptor) {
  const auto startMode = enumName(descriptor.startMode, startModes);
  if (!startMode.has_value() ||
      (descriptor.modeVersion != 1U && descriptor.modeVersion != 2U) ||
      descriptor.resolvedStartBarIndex > 9'007'199'254'740'991ULL ||
      descriptor.initialCapitalMicrodollars <= 0 ||
      descriptor.executionTimeframe != "ohlcv-1h" ||
      descriptor.pricePolicy != "retail-zero-fee-1bp-adverse" ||
      descriptor.numericPolicy != "fixed-point-v1") {
    return invalid("Simulated Trading descriptor is invalid");
  }
  const Json value{{"executionTimeframe", descriptor.executionTimeframe},
                   {"initialCapitalMicrodollars",
                    std::to_string(descriptor.initialCapitalMicrodollars)},
                   {"modeVersion", descriptor.modeVersion},
                   {"numericPolicy", descriptor.numericPolicy},
                   {"pricePolicy", descriptor.pricePolicy},
                   {"resolvedStartBarIndex", descriptor.resolvedStartBarIndex},
                   {"resolvedStartTimestampUnixMillis",
                    std::to_string(core::time::toUnixMillis(
                        descriptor.resolvedStartTimestamp))},
                   {"startMode", startMode.value()}};
  return core::serializeCanonicalJson(value);
}

core::Result<TradingDescriptor>
parseTradingDescriptor(const std::string_view canonicalJson) {
  auto parsed = core::parseCanonicalJson(canonicalJson);
  if (!parsed.ok()) {
    return parsed.error();
  }
  const auto &value = parsed.value();
  if (!hasExactKeys(value, {"executionTimeframe", "initialCapitalMicrodollars",
                            "modeVersion", "numericPolicy", "pricePolicy",
                            "resolvedStartBarIndex",
                            "resolvedStartTimestampUnixMillis", "startMode"}) ||
      !value.at("executionTimeframe").is_string() ||
      !value.at("modeVersion").is_number_unsigned() ||
      !value.at("numericPolicy").is_string() ||
      !value.at("pricePolicy").is_string() ||
      !value.at("startMode").is_string()) {
    return invalid("Simulated Trading descriptor JSON is invalid");
  }
  const auto mode = parseEnum<TradingStartMode>(
      value.at("startMode").get<std::string>(), startModes);
  const auto index = readUnsigned(value.at("resolvedStartBarIndex"));
  const auto capital = readSignedText(value.at("initialCapitalMicrodollars"));
  const auto timestamp =
      readSignedText(value.at("resolvedStartTimestampUnixMillis"));
  if (!mode.has_value() || !index.has_value() || !capital.has_value() ||
      !timestamp.has_value()) {
    return invalid("Simulated Trading descriptor value is invalid");
  }
  TradingDescriptor result{
      .modeVersion = value.at("modeVersion").get<std::uint32_t>(),
      .startMode = mode.value(),
      .resolvedStartBarIndex = index.value(),
      .resolvedStartTimestamp = core::time::fromUnixMillis(timestamp.value()),
      .initialCapitalMicrodollars = capital.value(),
      .executionTimeframe = value.at("executionTimeframe").get<std::string>(),
      .pricePolicy = value.at("pricePolicy").get<std::string>(),
      .numericPolicy = value.at("numericPolicy").get<std::string>(),
  };
  auto reserialized = serializeTradingDescriptor(result);
  if (!reserialized.ok() || reserialized.value() != canonicalJson) {
    return invalid(
        "Simulated Trading descriptor is not canonical or supported");
  }
  return result;
}

core::Result<std::string> serializeTradingRecord(const TradingRecord &record) {
  if (record.sequence > 9'007'199'254'740'991ULL) {
    return invalid("Simulated Trading record sequence exceeds the V1 limit");
  }
  auto payload = encodePayload(record.payload);
  if (!payload.is_object() || !payload.contains("recordType")) {
    return invalid("Simulated Trading record enum is invalid");
  }
  payload["sequence"] = record.sequence;
  payload["timestampUnixMillis"] =
      std::to_string(core::time::toUnixMillis(record.timestamp));
  return core::serializeCanonicalJson(payload);
}

core::Result<TradingRecord>
parseTradingRecord(const std::uint64_t sequence,
                   const core::Timestamp timestamp,
                   const std::string_view canonicalJson) {
  auto parsed = core::parseCanonicalJson(canonicalJson);
  if (!parsed.ok()) {
    return parsed.error();
  }
  const auto &value = parsed.value();
  if (!value.is_object() || !value.contains("recordType") ||
      !value.at("recordType").is_string() || !value.contains("sequence") ||
      !value.contains("timestampUnixMillis") ||
      readUnsigned(value.at("sequence")) != sequence ||
      readSignedText(value.at("timestampUnixMillis")) !=
          core::time::toUnixMillis(timestamp)) {
    return invalid("Simulated Trading record envelope is invalid");
  }
  const auto type = value.at("recordType").get<std::string>();
  auto payload = decodePayload(value, type);
  if (!payload.ok()) {
    return payload.error();
  }
  TradingRecord result{.sequence = sequence,
                       .timestamp = timestamp,
                       .payload = std::move(payload).value()};
  auto reserialized = serializeTradingRecord(result);
  if (!reserialized.ok() || reserialized.value() != canonicalJson) {
    return invalid("Simulated Trading record is not canonical");
  }
  return result;
}

} // namespace bte::results::detail
