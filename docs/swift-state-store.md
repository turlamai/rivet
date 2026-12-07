# Swift observable state

`RivetUI.RivetStateStore` is a main-actor observable projection of authoritative Racket state. It accepts any `RivetRPCClient`, including a compatible authenticated transport. Own one store per host session. SwiftUI views can observe it with `@ObservedObject` or own it with `@StateObject`.

## Read and write typed state

```swift
import Foundation
import RivetRuntime
import RivetUI

let counter = RivetStateKey<Int64>.int64("counter")
let enabled = RivetStateKey<Bool>.bool("enabled")
let selection = RivetStateKey<String>.string("selection").optional()
let samples = RivetStateKey<Int64>.int64("samples").list()

@MainActor
func updateCounter(_ store: RivetStateStore) async throws {
    let current = try await store.refresh(counter)
    _ = try await store.set(counter, value: current + 1)
}
```

The example is a read followed by a write, not an atomic increment; use a backend RPC for atomic business operations. Keys must match the Racket declaration. Primitive codecs cover Int64, String, Bool, Bytes (Foundation Data), and Any (RivetValue). Compose list and optional codecs or supply explicit throwing codecs for records and enums. RVT1 null is the only absent optional value; false, empty lists and empty strings remain distinct values. Nested optionals cannot encode multiple levels of absence with RVT1 null alone.

`try store.value(for: key)` returns nil for an unloaded key and throws for a loaded incompatible value. For an optional key, the outer optional represents loading and the inner optional represents the backend value. A typed operation decodes its RPC response; the raw projection can still contain an incompatible value, which typed reads report as an error.

## Events and lifecycle

Forward decoded transport events to `store.receive(eventName:value:)` on the main actor, preserving transport order. Its Bool result indicates whether the event was a valid state event. The store does not register a transport callback or schedule event delivery itself. Do not dispatch each event into an unrelated task and assume ordering.

Refresh initial state explicitly. Writes publish confirmed responses rather than optimistic values. A newer operation or state event for the same key supersedes a pending response. Different keys are independent. Superseded successful RPCs still return their own responses to their callers; the projection ignores them. This is local ordering protection, not a distributed revision or transaction protocol. Cancellation does not roll back backend side effects. Reset clears cached values and invalidates pending replies; disconnect old event sources before reusing a store for a new session, or construct a new store.

The store is an optional native UI layer. Generated RPC accessors and RVT1 framing remain unchanged. See [protocol](protocol.md) for the backend schema and state event contract.

## Local operation activity

Observe `store.activities` or query `store.activity(for: "counter")` to show a refresh spinner or disable editing while a write is pending. The activity is the most recently started unfinished local operation for a key, not a count of all transport requests. A state event can supersede its reply without clearing activity. Older completions cannot clear a newer operation's indicator. Failure, cancellation (when the operation returns), and reset clear the corresponding current indicator. A reset does not cancel underlying RPCs. Keep application errors in the view model and handle thrown errors explicitly.

## Editable controls

Use a main-actor `RivetStateEditor<Value>` for Equatable typed state when a native control needs a synchronous SwiftUI Binding but backend writes are asynchronous. Own it with the view model or StateObject, pass `editor.binding` to a TextField or Toggle, and call `try await editor.submit()` from an explicit Save action. Handle errors in the caller. Observe `isSubmitting` and `isDirty` to control buttons.

Initialize with a known value or refresh the store and explicitly synchronize the editor. The editor does not automatically subscribe to store changes. Call `synchronize()` when appropriate to update the baseline without discarding a dirty draft, or `synchronize(discardEdits: true)` to replace it. `discard()` restores the last baseline. A successful submission adopts the latest cached backend value as baseline; edits made during the RPC remain intact. Concurrent submissions on the same editor are rejected. Failed submissions preserve the draft. This is explicit commit, not write-through per keystroke, automatic conflict resolution, or a remote compare-and-set operation.

## Ordered host event delivery

Retain one `RivetStateEventRelay` per live host session. Create the relay on the main actor before starting the transport. Forward the serial transport event callback directly rather than spawning a separate task for each event.

```swift
// Inside the host's main-actor setup, after constructing its backend:
let store = RivetStateStore(client: backend.client)
let relay = RivetStateEventRelay(store: store, capacity: 256) {
    store.reset()
    // Mark this session's state projection unavailable; reconnect and
    // refresh the required state keys before enabling editing again.
}

// Retain store and relay in the session owner. Start the embedded backend
// on its normal startup queue, using its existing event callback:
try backend.start { name, value in
    _ = relay.receive(eventName: name, value: value)
}
```

The relay preserves serial callback order when delivering accepted events to the main actor. Its return value reports enqueue acceptance, not application delivery; unrelated events and invalid state events also return false. Continue routing non-state events to application logic through the host's existing event path. The bounded capacity counts queued events, not bytes or all in-flight RPC responses. An overflow invalidates the relay and calls the main-actor recovery handler once unless the host closes it first. Previously applied events are not rolled back.

During teardown, close the relay on the main actor before resetting the projection and stopping the transport. Never reuse a closed or overflowed relay. To recover, create a new session/relay and load the required state again. The relay does not establish ordering between independently scheduled RPC continuations and event delivery, and it does not register with the transport automatically. Applications requiring atomic read/modify/write or cross-client revisions must implement those operations in the backend.
