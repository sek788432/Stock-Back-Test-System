#include "ManualTradingResultCodec.h"

#include "Bte/Core/CanonicalJson.h"
#include "Bte/Core/Time.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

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
    std::pair{ManualTradingStartMode::selectedDate,
              std::string_view{"selectedDate"}},
    std::pair{ManualTradingStartMode::randomDayBlind,
              std::string_view{"randomDayBlind"}}};
constexpr std::array actionKinds{
    std::pair{ManualTradingActionKind::buyShares,
              std::string_view{"buyShares"}},
    std::pair{ManualTradingActionKind::buyCashPercent,
              std::string_view{"buyCashPercent"}},
    std::pair{ManualTradingActionKind::cancelOrder,
              std::string_view{"cancelOrder"}},
    std::pair{ManualTradingActionKind::closePosition,
              std::string_view{"closePosition"}},
    std::pair{ManualTradingActionKind::setProtection,
              std::string_view{"setProtection"}},
    std::pair{ManualTradingActionKind::removeProtection,
              std::string_view{"removeProtection"}},
    std::pair{ManualTradingActionKind::endSession,
              std::string_view{"endSession"}}};
constexpr std::array orderRoles{
    std::pair{ManualTradingOrderRole::entry, std::string_view{"entry"}},
    std::pair{ManualTradingOrderRole::discretionaryExit,
              std::string_view{"discretionaryExit"}},
    std::pair{ManualTradingOrderRole::stopLoss, std::string_view{"stopLoss"}},
    std::pair{ManualTradingOrderRole::takeProfit,
              std::string_view{"takeProfit"}}};
constexpr std::array orderTypes{
    std::pair{ManualTradingOrderType::market, std::string_view{"market"}},
    std::pair{ManualTradingOrderType::stop, std::string_view{"stop"}},
    std::pair{ManualTradingOrderType::limit, std::string_view{"limit"}}};
constexpr std::array orderStatuses{
    std::pair{ManualTradingOrderStatus::working, std::string_view{"working"}},
    std::pair{ManualTradingOrderStatus::filled, std::string_view{"filled"}},
    std::pair{ManualTradingOrderStatus::canceled, std::string_view{"canceled"}},
    std::pair{ManualTradingOrderStatus::rejected,
              std::string_view{"rejected"}}};
constexpr std::array fillReasons{
    std::pair{ManualTradingFillReason::nextBarOpen,
              std::string_view{"nextBarOpen"}},
    std::pair{ManualTradingFillReason::stopOpenGap,
              std::string_view{"stopOpenGap"}},
    std::pair{ManualTradingFillReason::stopTouch,
              std::string_view{"stopTouch"}},
    std::pair{ManualTradingFillReason::targetOpenGap,
              std::string_view{"targetOpenGap"}},
    std::pair{ManualTradingFillReason::targetTouch,
              std::string_view{"targetTouch"}}};
constexpr std::array terminalReasons{
    std::pair{ManualTradingTerminalReason::userEnded,
              std::string_view{"UserEnded"}},
    std::pair{ManualTradingTerminalReason::dataExhausted,
              std::string_view{"DataExhausted"}},
    std::pair{ManualTradingTerminalReason::interrupted,
              std::string_view{"Interrupted"}},
    std::pair{ManualTradingTerminalReason::canceled,
              std::string_view{"Canceled"}},
    std::pair{ManualTradingTerminalReason::failed, std::string_view{"Failed"}}};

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

Json encodePayload(const ManualTradingRecordPayload &payload) {
  return std::visit(
      []<typename T>(const T &record) -> Json {
        if constexpr (std::is_same_v<T, ManualTradingActionRecord>) {
          const auto kind = enumName(record.kind, actionKinds);
          if (!kind.has_value()) {
            return nullptr;
          }
          return {{"actionOrdinal", record.actionOrdinal},
                  {"effectiveBarIndex", record.effectiveBarIndex},
                  {"kind", kind.value()},
                  {"orderId", optionalText(record.orderId)},
                  {"percentBasisPoints",
                   record.percentBasisPoints.has_value()
                       ? Json(record.percentBasisPoints.value())
                       : Json(nullptr)},
                  {"quantityShares", optionalNumber(record.quantityShares)},
                  {"recordType", "action"},
                  {"side", optionalSide(record.side)},
                  {"sourceBarIndex", record.sourceBarIndex},
                  {"stopLossNanodollars",
                   optionalNumber(record.stopLossNanodollars)},
                  {"takeProfitNanodollars",
                   optionalNumber(record.takeProfitNanodollars)}};
        } else if constexpr (std::is_same_v<T, ManualTradingOrderRecord>) {
          const auto role = enumName(record.role, orderRoles);
          const auto type = enumName(record.type, orderTypes);
          const auto status = enumName(record.status, orderStatuses);
          if (!role.has_value() || !type.has_value() || !status.has_value() ||
              (record.side != OrderSide::buy &&
               record.side != OrderSide::sell)) {
            return nullptr;
          }
          return {
              {"activationBarIndex", record.activationBarIndex},
              {"ocoGroupId", optionalText(record.ocoGroupId)},
              {"orderId", record.orderId},
              {"quantityShares", optionalNumber(record.quantityShares)},
              {"reason", optionalText(record.reason)},
              {"recordType", "order"},
              {"replacesOrderId", optionalText(record.replacesOrderId)},
              {"revision", record.revision},
              {"role", role.has_value() ? Json(std::string{role.value()})
                                        : Json(nullptr)},
              {"side", record.side == OrderSide::buy
                           ? Json("buy")
                           : (record.side == OrderSide::sell ? Json("sell")
                                                             : Json("none"))},
              {"status", status.has_value() ? Json(std::string{status.value()})
                                            : Json(nullptr)},
              {"type", type.has_value() ? Json(std::string{type.value()})
                                        : Json(nullptr)}};
        } else if constexpr (std::is_same_v<T, ManualTradingFillRecord>) {
          const auto reason = enumName(record.reason, fillReasons);
          if (!reason.has_value() || (record.side != OrderSide::buy &&
                                      record.side != OrderSide::sell)) {
            return nullptr;
          }
          return {
              {"feeMicrodollars", std::to_string(record.feeMicrodollars)},
              {"fillId", record.fillId},
              {"notionalMicrodollars",
               std::to_string(record.notionalMicrodollars)},
              {"orderId", record.orderId},
              {"priceNanodollars", std::to_string(record.priceNanodollars)},
              {"quantityShares", std::to_string(record.quantityShares)},
              {"reason", reason.has_value() ? Json(std::string{reason.value()})
                                            : Json(nullptr)},
              {"recordType", "fill"},
              {"side", record.side == OrderSide::buy
                           ? Json("buy")
                           : (record.side == OrderSide::sell ? Json("sell")
                                                             : Json("none"))},
              {"slippageMicrodollars",
               std::to_string(record.slippageMicrodollars)},
              {"sourceBarIndex", record.sourceBarIndex}};
        } else if constexpr (std::is_same_v<T, ManualTradingPortfolioRecord>) {
          return {
              {"cashMicrodollars", std::to_string(record.cashMicrodollars)},
              {"equityMicrodollars", std::to_string(record.equityMicrodollars)},
              {"marketValueMicrodollars",
               std::to_string(record.marketValueMicrodollars)},
              {"markPriceNanodollars",
               std::to_string(record.markPriceNanodollars)},
              {"openBasisMicrodollars",
               std::to_string(record.openBasisMicrodollars)},
              {"positionShares", std::to_string(record.positionShares)},
              {"realizedPnlMicrodollars",
               std::to_string(record.realizedPnlMicrodollars)},
              {"recordType", "portfolio"},
              {"returnPartsPerBillion",
               std::to_string(record.returnPartsPerBillion)},
              {"sourceBarIndex", record.sourceBarIndex},
              {"totalPnlMicrodollars",
               std::to_string(record.totalPnlMicrodollars)},
              {"unrealizedPnlMicrodollars",
               std::to_string(record.unrealizedPnlMicrodollars)}};
        } else if constexpr (std::is_same_v<T, ManualTradingWarningRecord>) {
          return {{"code", record.code},
                  {"recordType", "warning"},
                  {"sourceBarIndex", record.sourceBarIndex},
                  {"text", record.text}};
        } else {
          const auto reason = enumName(record.reason, terminalReasons);
          if (!reason.has_value()) {
            return nullptr;
          }
          return {{"finalBarIndex", record.finalBarIndex},
                  {"reason", reason.has_value()
                                 ? Json(std::string{reason.value()})
                                 : Json(nullptr)},
                  {"recordType", "terminal"}};
        }
      },
      payload);
}

bool hasExactKeys(const Json &value,
                  const std::initializer_list<std::string_view> keys) {
  if (!value.is_object() || value.size() != keys.size()) {
    return false;
  }
  for (const auto key : keys) {
    if (!value.contains(key)) {
      return false;
    }
  }
  return true;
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

} // namespace

core::Result<std::string>
serializeManualTradingDescriptor(const ManualTradingDescriptor &descriptor) {
  const auto startMode = enumName(descriptor.startMode, startModes);
  if (!startMode.has_value() || descriptor.modeVersion != 1U ||
      descriptor.resolvedStartBarIndex > 9'007'199'254'740'991ULL ||
      descriptor.initialCapitalMicrodollars <= 0 ||
      descriptor.executionTimeframe != "ohlcv-1h" ||
      descriptor.pricePolicy != "retail-zero-fee-1bp-adverse" ||
      descriptor.numericPolicy != "fixed-point-v1") {
    return invalid("Manual Trading descriptor is invalid");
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

core::Result<ManualTradingDescriptor>
parseManualTradingDescriptor(const std::string_view canonicalJson) {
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
    return invalid("Manual Trading descriptor JSON is invalid");
  }
  const auto mode = parseEnum<ManualTradingStartMode>(
      value.at("startMode").get<std::string>(), startModes);
  const auto index = readUnsigned(value.at("resolvedStartBarIndex"));
  const auto capital = readSignedText(value.at("initialCapitalMicrodollars"));
  const auto timestamp =
      readSignedText(value.at("resolvedStartTimestampUnixMillis"));
  if (!mode.has_value() || !index.has_value() || !capital.has_value() ||
      !timestamp.has_value()) {
    return invalid("Manual Trading descriptor value is invalid");
  }
  ManualTradingDescriptor result{
      .modeVersion = value.at("modeVersion").get<std::uint32_t>(),
      .startMode = mode.value(),
      .resolvedStartBarIndex = index.value(),
      .resolvedStartTimestamp = core::time::fromUnixMillis(timestamp.value()),
      .initialCapitalMicrodollars = capital.value(),
      .executionTimeframe = value.at("executionTimeframe").get<std::string>(),
      .pricePolicy = value.at("pricePolicy").get<std::string>(),
      .numericPolicy = value.at("numericPolicy").get<std::string>(),
  };
  auto reserialized = serializeManualTradingDescriptor(result);
  if (!reserialized.ok() || reserialized.value() != canonicalJson) {
    return invalid("Manual Trading descriptor is not canonical or supported");
  }
  return result;
}

core::Result<std::string>
serializeManualTradingRecord(const ManualTradingRecord &record) {
  if (record.sequence > 9'007'199'254'740'991ULL) {
    return invalid("Manual Trading record sequence exceeds the V1 limit");
  }
  auto payload = encodePayload(record.payload);
  if (!payload.is_object() || !payload.contains("recordType")) {
    return invalid("Manual Trading record enum is invalid");
  }
  payload["sequence"] = record.sequence;
  payload["timestampUnixMillis"] =
      std::to_string(core::time::toUnixMillis(record.timestamp));
  return core::serializeCanonicalJson(payload);
}

core::Result<ManualTradingRecord>
parseManualTradingRecord(const std::uint64_t sequence,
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
    return invalid("Manual Trading record envelope is invalid");
  }
  const auto type = value.at("recordType").get<std::string>();
  const auto readIndex = [&](const std::string_view key) {
    return value.contains(key) ? readUnsigned(value.at(key))
                               : std::optional<std::uint64_t>{};
  };
  const auto readNullableInteger = [&](const std::string_view key,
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
  };
  const auto readNullableString = [&](const std::string_view key, bool &valid) {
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
  };
  const auto readRequiredString = [&](const std::string_view key, bool &valid) {
    if (!value.contains(key) || !value.at(key).is_string()) {
      valid = false;
      return std::string{};
    }
    return value.at(key).get<std::string>();
  };
  auto payload = ManualTradingRecordPayload{};
  bool valid = true;
  if (type == "action" &&
      hasExactKeys(value,
                   {"actionOrdinal", "effectiveBarIndex", "kind", "orderId",
                    "percentBasisPoints", "quantityShares", "recordType",
                    "sequence", "side", "sourceBarIndex", "stopLossNanodollars",
                    "takeProfitNanodollars", "timestampUnixMillis"})) {
    const auto ordinal = readIndex("actionOrdinal");
    const auto source = readIndex("sourceBarIndex");
    const auto effective = readIndex("effectiveBarIndex");
    const auto kind = parseEnum<ManualTradingActionKind>(
        value.at("kind").is_string() ? value.at("kind").get<std::string>()
                                     : std::string{},
        actionKinds);
    const auto orderId = readNullableString("orderId", valid);
    const auto quantity = readNullableInteger("quantityShares", valid);
    const auto stop = readNullableInteger("stopLossNanodollars", valid);
    const auto target = readNullableInteger("takeProfitNanodollars", valid);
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
      return invalid("Manual Trading action record is invalid");
    }
    payload = ManualTradingActionRecord{.actionOrdinal = ordinal.value(),
                                        .sourceBarIndex = source.value(),
                                        .effectiveBarIndex = effective.value(),
                                        .kind = kind.value(),
                                        .orderId = orderId,
                                        .side = side,
                                        .quantityShares = quantity,
                                        .percentBasisPoints = percent,
                                        .stopLossNanodollars = stop,
                                        .takeProfitNanodollars = target};
  } else if (type == "order" &&
             hasExactKeys(value,
                          {"activationBarIndex", "ocoGroupId", "orderId",
                           "quantityShares", "reason", "recordType",
                           "replacesOrderId", "revision", "role", "sequence",
                           "side", "status", "timestampUnixMillis", "type"})) {
    const auto activation = readIndex("activationBarIndex");
    const auto revision = readIndex("revision");
    const auto orderId = readRequiredString("orderId", valid);
    const auto role = parseEnum<ManualTradingOrderRole>(
        readRequiredString("role", valid), orderRoles);
    const auto orderType = parseEnum<ManualTradingOrderType>(
        readRequiredString("type", valid), orderTypes);
    const auto status = parseEnum<ManualTradingOrderStatus>(
        readRequiredString("status", valid), orderStatuses);
    const auto side = parseSide(value.at("side"));
    const auto quantity = readNullableInteger("quantityShares", valid);
    const auto group = readNullableString("ocoGroupId", valid);
    const auto replaces = readNullableString("replacesOrderId", valid);
    const auto reason = readNullableString("reason", valid);
    if (!activation.has_value() || !revision.has_value() || orderId.empty() ||
        !role.has_value() || !orderType.has_value() || !status.has_value() ||
        !side.has_value() ||
        (*side != OrderSide::buy && *side != OrderSide::sell) || !valid) {
      return invalid("Manual Trading order record is invalid");
    }
    payload = ManualTradingOrderRecord{.orderId = orderId,
                                       .revision = revision.value(),
                                       .ocoGroupId = group,
                                       .replacesOrderId = replaces,
                                       .role = role.value(),
                                       .side = side.value(),
                                       .type = orderType.value(),
                                       .quantityShares = quantity,
                                       .activationBarIndex = activation.value(),
                                       .status = status.value(),
                                       .reason = reason};
  } else if (type == "fill" &&
             hasExactKeys(value,
                          {"feeMicrodollars", "fillId", "notionalMicrodollars",
                           "orderId", "priceNanodollars", "quantityShares",
                           "reason", "recordType", "sequence", "side",
                           "slippageMicrodollars", "sourceBarIndex",
                           "timestampUnixMillis"})) {
    const auto fillId = readRequiredString("fillId", valid);
    const auto orderId = readRequiredString("orderId", valid);
    const auto source = readIndex("sourceBarIndex");
    const auto side = parseSide(value.at("side"));
    const auto quantity = readSignedText(value.at("quantityShares"));
    const auto price = readSignedText(value.at("priceNanodollars"));
    const auto notional = readSignedText(value.at("notionalMicrodollars"));
    const auto fee = readSignedText(value.at("feeMicrodollars"));
    const auto slippage = readSignedText(value.at("slippageMicrodollars"));
    const auto reason = parseEnum<ManualTradingFillReason>(
        readRequiredString("reason", valid), fillReasons);
    if (fillId.empty() || orderId.empty() || !source.has_value() ||
        !side.has_value() ||
        (*side != OrderSide::buy && *side != OrderSide::sell) ||
        !quantity.has_value() || !price.has_value() || !notional.has_value() ||
        !fee.has_value() || !slippage.has_value() || !reason.has_value() ||
        !valid) {
      return invalid("Manual Trading fill record is invalid");
    }
    payload = ManualTradingFillRecord{.fillId = fillId,
                                      .orderId = orderId,
                                      .sourceBarIndex = source.value(),
                                      .side = side.value(),
                                      .quantityShares = quantity.value(),
                                      .priceNanodollars = price.value(),
                                      .notionalMicrodollars = notional.value(),
                                      .feeMicrodollars = fee.value(),
                                      .slippageMicrodollars = slippage.value(),
                                      .reason = reason.value()};
  } else if (type == "portfolio" &&
             hasExactKeys(
                 value, {"cashMicrodollars", "equityMicrodollars",
                         "marketValueMicrodollars", "markPriceNanodollars",
                         "openBasisMicrodollars", "positionShares",
                         "realizedPnlMicrodollars", "recordType",
                         "returnPartsPerBillion", "sequence", "sourceBarIndex",
                         "timestampUnixMillis", "totalPnlMicrodollars",
                         "unrealizedPnlMicrodollars"})) {
    const auto source = readIndex("sourceBarIndex");
    const auto cash = readSignedText(value.at("cashMicrodollars"));
    const auto position = readSignedText(value.at("positionShares"));
    const auto basis = readSignedText(value.at("openBasisMicrodollars"));
    const auto mark = readSignedText(value.at("markPriceNanodollars"));
    const auto marketValue =
        readSignedText(value.at("marketValueMicrodollars"));
    const auto equity = readSignedText(value.at("equityMicrodollars"));
    const auto realized = readSignedText(value.at("realizedPnlMicrodollars"));
    const auto unrealized =
        readSignedText(value.at("unrealizedPnlMicrodollars"));
    const auto total = readSignedText(value.at("totalPnlMicrodollars"));
    const auto returnValue = readSignedText(value.at("returnPartsPerBillion"));
    if (!source.has_value() || !cash.has_value() || !position.has_value() ||
        !basis.has_value() || !mark.has_value() || !marketValue.has_value() ||
        !equity.has_value() || !realized.has_value() ||
        !unrealized.has_value() || !total.has_value() ||
        !returnValue.has_value()) {
      return invalid("Manual Trading portfolio record is invalid");
    }
    payload = ManualTradingPortfolioRecord{
        .sourceBarIndex = source.value(),
        .cashMicrodollars = cash.value(),
        .positionShares = position.value(),
        .openBasisMicrodollars = basis.value(),
        .markPriceNanodollars = mark.value(),
        .marketValueMicrodollars = marketValue.value(),
        .equityMicrodollars = equity.value(),
        .realizedPnlMicrodollars = realized.value(),
        .unrealizedPnlMicrodollars = unrealized.value(),
        .totalPnlMicrodollars = total.value(),
        .returnPartsPerBillion = returnValue.value()};
  } else if (type == "warning" &&
             hasExactKeys(value,
                          {"code", "recordType", "sequence", "sourceBarIndex",
                           "text", "timestampUnixMillis"})) {
    const auto source = readIndex("sourceBarIndex");
    const auto code = readRequiredString("code", valid);
    const auto text = readRequiredString("text", valid);
    if (!source.has_value() || code.empty() || text.empty() || !valid) {
      return invalid("Manual Trading warning record is invalid");
    }
    payload = ManualTradingWarningRecord{
        .sourceBarIndex = source.value(), .code = code, .text = text};
  } else if (type == "terminal" &&
             hasExactKeys(value, {"finalBarIndex", "reason", "recordType",
                                  "sequence", "timestampUnixMillis"})) {
    const auto finalBar = readIndex("finalBarIndex");
    const auto reason = parseEnum<ManualTradingTerminalReason>(
        readRequiredString("reason", valid), terminalReasons);
    if (!finalBar.has_value() || !reason.has_value() || !valid) {
      return invalid("Manual Trading terminal record is invalid");
    }
    payload = ManualTradingTerminalRecord{.reason = reason.value(),
                                          .finalBarIndex = finalBar.value()};
  } else {
    return invalid("Manual Trading record type or fields are unsupported");
  }
  ManualTradingRecord result{.sequence = sequence,
                             .timestamp = timestamp,
                             .payload = std::move(payload)};
  auto reserialized = serializeManualTradingRecord(result);
  if (!reserialized.ok() || reserialized.value() != canonicalJson) {
    return invalid("Manual Trading record is not canonical");
  }
  return result;
}

} // namespace bte::results::detail
