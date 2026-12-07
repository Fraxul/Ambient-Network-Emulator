#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// Incremental (SAX-style) JSON parser: the document is fed in pieces of any size, and a Handler is
// told about every value as it completes, along with its path from the root. Nothing is kept but
// the path and the value being read, so memory use doesn't grow with the document; that is what
// lets the ESP32 read the National Weather Service's 160 KB hourly forecast.
//
// Strings longer than kMaxStringLength are truncated (the rest is parsed and dropped). Numbers are
// reported as their source text. Portable.
class JSONStreamParser {
public:
  static constexpr size_t kMaxStringLength = 512;
  static constexpr size_t kMaxDepth = 16;

  // Matches any key or array index in matchesPath().
  static constexpr std::string_view kAnyElement = "*";

  enum class ValueType : uint8_t {
    kString,
    kNumber,
    kBoolean, // text is "true" or "false"
    kNull,
  };

  enum class Status : uint8_t {
    kNeedsMoreInput, // the document isn't complete yet
    kComplete, // a whole document has been read (only whitespace may follow)
    kStopped, // the handler asked to stop
    kError, // not valid JSON, or nested deeper than kMaxDepth
  };

  class Handler {
  public:
    virtual ~Handler() = default;

    // A scalar value, at parser.path(). Return false to stop parsing.
    virtual bool handleValue(const JSONStreamParser&, ValueType, const std::string& text) = 0;
    // An object or array starts or ends; parser.path() is the container's own path.
    virtual bool handleContainerStart(const JSONStreamParser&, bool /*isArray*/) { return true; }
    virtual bool handleContainerEnd(const JSONStreamParser&, bool /*isArray*/) { return true; }
  };

  explicit JSONStreamParser(Handler*);

  // Parses the next piece of the document. Once the status is anything but kNeedsMoreInput,
  // further input is ignored.
  Status parse(std::string_view input);
  // The input has ended: completes a number at the very end of the document. Returns the final
  // status (kNeedsMoreInput becomes kError: the document was cut short).
  Status finish();

  Status status() const { return m_status; }

  // Path of the current value: one element per enclosing container, the object key or the array
  // index (as decimal text) of the value within it.
  size_t depth() const { return m_containers.size(); }
  const std::string& pathElement(size_t level) const;
  // Index of the value in the array at `level`; 0 for objects.
  size_t arrayIndex(size_t level) const { return m_containers[level].index; }
  // Whether the path is exactly `pattern`, with kAnyElement matching any key or index.
  bool matchesPath(std::initializer_list<std::string_view> pattern) const;

private:
  enum class State : uint8_t {
    kValue, // expecting a value
    kFirstKeyOrObjectEnd, // just after '{'
    kKey, // after ',' in an object
    kColon,
    kFirstValueOrArrayEnd, // just after '['
    kAfterValue, // expecting ',' or the end of the container
    kString,
    kStringEscape,
    kStringUnicode, // reading the 4 hex digits of \u
    kNumber,
    kLiteral, // true / false / null
    kDone,
  };

  struct Container {
    bool isArray;
    size_t index;
    std::string key; // objects: key of the current value; arrays: the index as text
  };

  bool consume(char);
  bool startValue(char);
  bool finishValue(ValueType);
  bool finishString();
  bool finishNumber();
  bool finishLiteral();
  bool closeContainer(bool isArray);
  void appendCharacter(char);
  void appendCodePoint(uint32_t);

  Handler* m_handler;
  Status m_status = Status::kNeedsMoreInput;
  State m_state = State::kValue;
  std::vector<Container> m_containers;
  std::string m_text; // the string, number or literal being read
  bool m_isReadingKey = false;
  uint32_t m_unicodeValue = 0;
  uint32_t m_unicodeDigitCount = 0;
  uint32_t m_highSurrogate = 0; // pending first half of a UTF-16 surrogate pair
};
