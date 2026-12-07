#include "common/JSONStreamParser.h"

namespace {

bool isWhitespace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

int32_t hexDigitValue(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

constexpr uint32_t kReplacementCharacter = 0xFFFD;

} // namespace

JSONStreamParser::JSONStreamParser(Handler* handler) :
  m_handler(handler) {}

JSONStreamParser::Status JSONStreamParser::parse(std::string_view input) {
  for (const char c : input) {
    if (m_status != Status::kNeedsMoreInput)
      break;
    consume(c);
  }
  return m_status;
}

JSONStreamParser::Status JSONStreamParser::finish() {
  // A number or literal at the top level only ends at the end of the input.
  if (m_status == Status::kNeedsMoreInput && m_containers.empty() && (m_state == State::kNumber || m_state == State::kLiteral))
    consume(' ');
  if (m_status == Status::kNeedsMoreInput)
    m_status = Status::kError;
  return m_status;
}

const std::string& JSONStreamParser::pathElement(size_t level) const { return m_containers[level].key; }

bool JSONStreamParser::matchesPath(std::initializer_list<std::string_view> pattern) const {
  if (pattern.size() != m_containers.size())
    return false;
  size_t level = 0;
  for (const std::string_view element : pattern) {
    if (element != kAnyElement && element != m_containers[level].key)
      return false;
    ++level;
  }
  return true;
}

// Returns false once parsing has ended (stopped by the handler, or an error).
bool JSONStreamParser::consume(char c) {
  switch (m_state) {
    case State::kString:
      if (c == '"')
        return finishString();
      if (c == '\\') {
        m_state = State::kStringEscape;
        return true;
      }
      if (static_cast<unsigned char>(c) < 0x20)
        break; // control characters must be escaped
      appendCharacter(c);
      return true;

    case State::kStringEscape: {
      char unescaped = 0;
      switch (c) {
        case '"': unescaped = '"'; break;
        case '\\': unescaped = '\\'; break;
        case '/': unescaped = '/'; break;
        case 'b': unescaped = '\b'; break;
        case 'f': unescaped = '\f'; break;
        case 'n': unescaped = '\n'; break;
        case 'r': unescaped = '\r'; break;
        case 't': unescaped = '\t'; break;
        case 'u':
          m_unicodeValue = 0;
          m_unicodeDigitCount = 0;
          m_state = State::kStringUnicode;
          return true;
        default: break;
      }
      if (!unescaped)
        break;
      appendCharacter(unescaped);
      m_state = State::kString;
      return true;
    }

    case State::kStringUnicode: {
      const int32_t digit = hexDigitValue(c);
      if (digit < 0)
        break;
      m_unicodeValue = m_unicodeValue * 16 + static_cast<uint32_t>(digit);
      if (++m_unicodeDigitCount < 4)
        return true;
      m_state = State::kString;
      const uint32_t value = m_unicodeValue;
      if (value >= 0xD800 && value <= 0xDBFF) {
        if (m_highSurrogate)
          appendCodePoint(kReplacementCharacter);
        m_highSurrogate = value;
      } else if (value >= 0xDC00 && value <= 0xDFFF) {
        const uint32_t highSurrogate = m_highSurrogate;
        m_highSurrogate = 0;
        appendCodePoint(highSurrogate ? 0x10000 + ((highSurrogate - 0xD800) << 10) + (value - 0xDC00) : kReplacementCharacter);
      } else {
        if (m_highSurrogate) {
          m_highSurrogate = 0;
          appendCodePoint(kReplacementCharacter);
        }
        appendCodePoint(value);
      }
      return true;
    }

    case State::kNumber:
      if (isDigit(c) || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
        appendCharacter(c);
        return true;
      }
      return finishNumber() && consume(c);

    case State::kLiteral:
      if (c >= 'a' && c <= 'z') {
        appendCharacter(c);
        return true;
      }
      return finishLiteral() && consume(c);

    default:
      if (isWhitespace(c))
        return true;
      switch (m_state) {
        case State::kValue: return startValue(c);
        case State::kFirstValueOrArrayEnd: return c == ']' ? closeContainer(true) : startValue(c);
        case State::kFirstKeyOrObjectEnd:
        case State::kKey:
          if (c == '}' && m_state == State::kFirstKeyOrObjectEnd)
            return closeContainer(false);
          if (c != '"')
            break;
          m_text.clear();
          m_isReadingKey = true;
          m_state = State::kString;
          return true;
        case State::kColon:
          if (c != ':')
            break;
          m_state = State::kValue;
          return true;
        case State::kAfterValue: {
          Container& container = m_containers.back();
          if (c == (container.isArray ? ']' : '}'))
            return closeContainer(container.isArray);
          if (c != ',')
            break;
          if (container.isArray) {
            ++container.index;
            container.key = std::to_string(container.index);
            m_state = State::kValue;
          } else {
            m_state = State::kKey;
          }
          return true;
        }
        default: break;
      }
      break;
  }
  m_status = Status::kError;
  return false;
}

bool JSONStreamParser::startValue(char c) {
  if (c == '{' || c == '[') {
    const bool isArray = c == '[';
    if (m_containers.size() >= kMaxDepth) {
      m_status = Status::kError;
      return false;
    }
    if (!m_handler->handleContainerStart(*this, isArray)) {
      m_status = Status::kStopped;
      return false;
    }
    m_containers.push_back(Container{isArray, 0, isArray ? "0" : ""});
    m_state = isArray ? State::kFirstValueOrArrayEnd : State::kFirstKeyOrObjectEnd;
    return true;
  }
  m_text.clear();
  if (c == '"') {
    m_isReadingKey = false;
    m_state = State::kString;
    return true;
  }
  if (c == '-' || isDigit(c)) {
    m_text += c;
    m_state = State::kNumber;
    return true;
  }
  if (c == 't' || c == 'f' || c == 'n') {
    m_text += c;
    m_state = State::kLiteral;
    return true;
  }
  m_status = Status::kError;
  return false;
}

bool JSONStreamParser::finishValue(ValueType type) {
  if (!m_handler->handleValue(*this, type, m_text)) {
    m_status = Status::kStopped;
    return false;
  }
  if (m_containers.empty()) {
    m_state = State::kDone;
    m_status = Status::kComplete;
  } else {
    m_state = State::kAfterValue;
  }
  return true;
}

bool JSONStreamParser::finishString() {
  if (m_highSurrogate) {
    m_highSurrogate = 0;
    appendCodePoint(kReplacementCharacter);
  }
  if (!m_isReadingKey)
    return finishValue(ValueType::kString);
  m_containers.back().key = m_text;
  m_state = State::kColon;
  return true;
}

bool JSONStreamParser::finishNumber() {
  // Light validation: the handler converts the text and rejects what it can't use.
  bool hasDigit = false;
  for (const char c : m_text)
    hasDigit = hasDigit || isDigit(c);
  if (!hasDigit) {
    m_status = Status::kError;
    return false;
  }
  return finishValue(ValueType::kNumber);
}

bool JSONStreamParser::finishLiteral() {
  if (m_text == "true" || m_text == "false")
    return finishValue(ValueType::kBoolean);
  if (m_text == "null")
    return finishValue(ValueType::kNull);
  m_status = Status::kError;
  return false;
}

bool JSONStreamParser::closeContainer(bool isArray) {
  m_containers.pop_back();
  if (!m_handler->handleContainerEnd(*this, isArray)) {
    m_status = Status::kStopped;
    return false;
  }
  if (m_containers.empty()) {
    m_state = State::kDone;
    m_status = Status::kComplete;
  } else {
    m_state = State::kAfterValue;
  }
  return true;
}

void JSONStreamParser::appendCharacter(char c) {
  if (m_highSurrogate) {
    m_highSurrogate = 0;
    appendCodePoint(kReplacementCharacter);
  }
  if (m_text.size() < kMaxStringLength)
    m_text += c;
}

void JSONStreamParser::appendCodePoint(uint32_t codePoint) {
  // UTF-8; never splits a character at the length limit.
  char bytes[4];
  size_t length = 0;
  if (codePoint < 0x80) {
    bytes[length++] = static_cast<char>(codePoint);
  } else if (codePoint < 0x800) {
    bytes[length++] = static_cast<char>(0xC0 | (codePoint >> 6));
    bytes[length++] = static_cast<char>(0x80 | (codePoint & 0x3F));
  } else if (codePoint < 0x10000) {
    bytes[length++] = static_cast<char>(0xE0 | (codePoint >> 12));
    bytes[length++] = static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
    bytes[length++] = static_cast<char>(0x80 | (codePoint & 0x3F));
  } else {
    bytes[length++] = static_cast<char>(0xF0 | (codePoint >> 18));
    bytes[length++] = static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
    bytes[length++] = static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
    bytes[length++] = static_cast<char>(0x80 | (codePoint & 0x3F));
  }
  if (m_text.size() + length <= kMaxStringLength)
    m_text.append(bytes, length);
}
