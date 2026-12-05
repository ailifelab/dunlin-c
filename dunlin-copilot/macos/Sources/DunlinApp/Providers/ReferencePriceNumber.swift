import Foundation

// Extract the selected original number token. Decimal/Double must not round a
// source value before its supported precision is checked. No network or state.
enum ReferencePriceNumber {
  static func input(data: Data, path: [String]) throws -> String {
    guard data.count <= PublicModelPricing.maximumBytes else { throw ReferencePricingError.oversized }
    let scanner = Scanner(bytes: Array(data))
    var range = 0..<data.count
    for key in path {
      guard let next = try scanner.member(key, in: range) else { throw ReferencePricingError.unavailable }
      range = next
    }
    guard range.count <= 64, let token = String(bytes: scanner.bytes[range], encoding: .ascii) else {
      throw ReferencePricingError.unavailable
    }
    return try canonical(token)
  }

  private static func digits(_ s: Substring) -> Bool {
    !s.isEmpty && s.utf8.allSatisfy { (48...57).contains($0) }
  }
  private static func canonical(_ token: String) throws -> String {
    let exponentParts = token.split(omittingEmptySubsequences: false, whereSeparator: { $0 == "e" || $0 == "E" })
    guard (1...2).contains(exponentParts.count), !token.hasPrefix("-"),
      !token.hasSuffix("e"), !token.hasSuffix("E") else { throw ReferencePricingError.unavailable }
    var exponent = 0
    if exponentParts.count == 2 {
      let raw = exponentParts[1]
      let magnitude = raw.first == "+" || raw.first == "-" ? raw.dropFirst() : raw
      guard digits(magnitude), let parsed = Int(raw), (-18...18).contains(parsed) else {
        throw ReferencePricingError.unavailable
      }
      exponent = parsed
    }
    let parts = exponentParts[0].split(separator: ".", omittingEmptySubsequences: false)
    guard (1...2).contains(parts.count), digits(parts[0]), parts[0].count <= 18,
      (parts[0].count == 1 || parts[0].first != "0"),
      parts.count == 1 || (digits(parts[1]) && parts[1].count <= 18) else {
      throw ReferencePricingError.unavailable
    }
    let combined = String(parts[0]) + (parts.count == 2 ? String(parts[1]) : "")
    let position = parts[0].count + exponent
    var integer: String, fraction: String
    if position <= 0 {
      integer = "0"; fraction = String(repeating: "0", count: -position) + combined
    } else if position >= combined.count {
      integer = combined + String(repeating: "0", count: position - combined.count); fraction = ""
    } else {
      let split = combined.index(combined.startIndex, offsetBy: position)
      integer = String(combined[..<split]); fraction = String(combined[split...])
    }
    while integer.count > 1 && integer.first == "0" { integer.removeFirst() }
    while fraction.last == "0" { fraction.removeLast() }
    guard integer.count <= 18, fraction.count <= 18 else { throw ReferencePricingError.unavailable }
    return fraction.isEmpty ? integer : integer + "." + fraction
  }

  private struct Scanner {
    let bytes: [UInt8]
    private func space(_ i: inout Int, _ end: Int) {
      while i < end && [9, 10, 13, 32].contains(bytes[i]) { i += 1 }
    }
    private func string(_ i: inout Int, _ end: Int) throws {
      guard i < end && bytes[i] == 34 else { throw ReferencePricingError.invalidResponse }
      i += 1
      while i < end {
        if bytes[i] == 34 { i += 1; return }
        if bytes[i] == 92 {
          i += 2
          guard i <= end else { throw ReferencePricingError.invalidResponse }
        } else {
          guard bytes[i] >= 32 else { throw ReferencePricingError.invalidResponse }
          i += 1
        }
      }
      throw ReferencePricingError.invalidResponse
    }
    private func value(_ i: inout Int, _ end: Int, _ depth: Int) throws {
      guard depth <= 128 else { throw ReferencePricingError.invalidResponse }
      space(&i, end)
      guard i < end else { throw ReferencePricingError.invalidResponse }
      switch bytes[i] {
      case 34: try string(&i, end)
      case 123, 91:
        let object = bytes[i] == 123, close: UInt8 = bytes[i] == 123 ? 125 : 93
        i += 1; space(&i, end)
        if i < end && bytes[i] == close { i += 1; return }
        while i < end {
          if object {
            try string(&i, end); space(&i, end)
            guard i < end && bytes[i] == 58 else { throw ReferencePricingError.invalidResponse }
            i += 1
          }
          try value(&i, end, depth + 1); space(&i, end)
          guard i < end else { throw ReferencePricingError.invalidResponse }
          if bytes[i] == close { i += 1; return }
          guard bytes[i] == 44 else { throw ReferencePricingError.invalidResponse }
          i += 1; space(&i, end)
        }
        throw ReferencePricingError.invalidResponse
      default:
        let start = i
        while i < end && ![9, 10, 13, 32, 44, 93, 125].contains(bytes[i]) { i += 1 }
        guard i > start else { throw ReferencePricingError.invalidResponse }
      }
    }
    func member(_ wanted: String, in range: Range<Int>) throws -> Range<Int>? {
      var i = range.lowerBound
      space(&i, range.upperBound)
      guard i < range.upperBound && bytes[i] == 123 else { return nil }
      i += 1; space(&i, range.upperBound)
      var result: Range<Int>?, keys = Set<String>()
      if i < range.upperBound && bytes[i] == 125 { return nil }
      while i < range.upperBound {
        let start = i
        try string(&i, range.upperBound)
        let key = try JSONDecoder().decode(String.self, from: Data(bytes[start..<i]))
        guard !key.unicodeScalars.contains(where: { $0.value == 0 }), keys.insert(key).inserted else {
          throw ReferencePricingError.invalidResponse
        }
        space(&i, range.upperBound)
        guard i < range.upperBound && bytes[i] == 58 else { throw ReferencePricingError.invalidResponse }
        i += 1; space(&i, range.upperBound)
        let valueStart = i
        try value(&i, range.upperBound, 0)
        if key == wanted { result = valueStart..<i }
        space(&i, range.upperBound)
        guard i < range.upperBound else { throw ReferencePricingError.invalidResponse }
        if bytes[i] == 125 {
          i += 1; space(&i, range.upperBound)
          guard i == range.upperBound else { throw ReferencePricingError.invalidResponse }
          return result
        }
        guard bytes[i] == 44 else { throw ReferencePricingError.invalidResponse }
        i += 1; space(&i, range.upperBound)
      }
      throw ReferencePricingError.invalidResponse
    }
  }
}
