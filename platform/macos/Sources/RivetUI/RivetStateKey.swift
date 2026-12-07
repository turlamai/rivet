import Foundation
import RivetRuntime

/// A typed name and codec for a backend state declaration. The codec must
/// match the declared RVT1 value type; decoding errors are never hidden.
public struct RivetStateKey<Value: Sendable>: Sendable {
    public let name: String
    public let encode: @Sendable (Value) throws -> RivetValue
    public let decode: @Sendable (RivetValue) throws -> Value

    public init(
        _ name: String,
        encode: @escaping @Sendable (Value) throws -> RivetValue,
        decode: @escaping @Sendable (RivetValue) throws -> Value
    ) {
        self.name = name
        self.encode = encode
        self.decode = decode
    }
}

public enum RivetStateCodecError: Error, Equatable, Sendable {
    case typeMismatch(name: String, expected: String)
}

public extension RivetStateKey where Value == Int64 {
    static func int64(_ name: String) -> Self {
        Self(name, encode: { .int64($0) }, decode: {
            guard case .int64(let value) = $0 else {
                throw RivetStateCodecError.typeMismatch(name: name, expected: "int64")
            }
            return value
        })
    }
}

public extension RivetStateKey where Value == String {
    static func string(_ name: String) -> Self {
        Self(name, encode: { .string($0) }, decode: {
            guard case .string(let value) = $0 else {
                throw RivetStateCodecError.typeMismatch(name: name, expected: "string")
            }
            return value
        })
    }
}

public extension RivetStateKey where Value == Bool {
    static func bool(_ name: String) -> Self {
        Self(name, encode: { .bool($0) }, decode: {
            guard case .bool(let value) = $0 else {
                throw RivetStateCodecError.typeMismatch(name: name, expected: "bool")
            }
            return value
        })
    }
}

public extension RivetStateKey where Value == Data {
    static func bytes(_ name: String) -> Self {
        Self(name, encode: { .bytes($0) }, decode: {
            guard case .bytes(let value) = $0 else {
                throw RivetStateCodecError.typeMismatch(name: name, expected: "bytes")
            }
            return value
        })
    }
}

public extension RivetStateKey where Value == RivetValue {
    static func any(_ name: String) -> Self {
        Self(name, encode: { $0 }, decode: { $0 })
    }
}

public extension RivetStateKey {
    /// Compose the value codec into a list codec for the same state name.
    func list() -> RivetStateKey<[Value]> {
        RivetStateKey<[Value]>(name, encode: { values in
            .list(try values.map { try self.encode($0) })
        }, decode: { raw in
            guard case .list(let values) = raw else {
                throw RivetStateCodecError.typeMismatch(name: self.name, expected: "list")
            }
            return try values.map { try self.decode($0) }
        })
    }

    /// Compose an optional codec. Only RVT1 null represents absence.
    func optional() -> RivetStateKey<Value?> {
        RivetStateKey<Value?>(name, encode: { value in
            guard let value else { return .null }
            return try self.encode(value)
        }, decode: { raw in
            if case .null = raw { return nil }
            return try self.decode(raw)
        })
    }
}

public extension RivetStateStore {
    /// Nil means not loaded. A loaded but incompatible value throws.
    func value<Value>(for key: RivetStateKey<Value>) throws -> Value? {
        guard let raw = value(for: key.name) else { return nil }
        return try key.decode(raw)
    }

    @discardableResult
    func refresh<Value>(_ key: RivetStateKey<Value>) async throws -> Value {
        try key.decode(await refresh(key.name))
    }

    @discardableResult
    func set<Value>(_ key: RivetStateKey<Value>, value: Value) async throws -> Value {
        let raw = try key.encode(value)
        return try key.decode(await set(key.name, value: raw))
    }
}
