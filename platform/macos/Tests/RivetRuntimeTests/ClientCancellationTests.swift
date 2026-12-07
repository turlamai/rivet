import Foundation
import Darwin
import Testing
@testable import RivetRuntime

private actor AsyncGate {
    private var openState = false
    private var waiters: [CheckedContinuation<Void, Never>] = []

    func wait() async {
        if openState { return }
        await withCheckedContinuation { continuation in
            waiters.append(continuation)
        }
    }

    func open() {
        guard !openState else { return }
        openState = true
        let pending = waiters
        waiters.removeAll()
        for continuation in pending {
            continuation.resume()
        }
    }
}

private struct ClientHarness {
    let client: RivetClient
    let backendInput: FileHandle
    let backendOutput: FileHandle

    func close() {
        client.stop()
        try? backendOutput.close()
        try? backendInput.close()
    }
}

private enum TestPipeError: Error { case deadline, pollFailed }

private func readExactly(_ handle: FileHandle, count: Int) throws -> Data {
    if count == 0 { return Data() }
    var result = Data()
    result.reserveCapacity(count)
    let clock = ContinuousClock()
    let deadline = clock.now.advanced(by: .seconds(10))
    while result.count < count {
        guard clock.now < deadline else { throw TestPipeError.deadline }
        var descriptor = pollfd(fd: handle.fileDescriptor, events: Int16(POLLIN), revents: 0)
        let ready = Darwin.poll(&descriptor, 1, 100)
        if ready < 0 && errno == EINTR { continue }
        guard ready >= 0 else { throw TestPipeError.pollFailed }
        if ready == 0 { continue }
        guard descriptor.revents & Int16(POLLIN | POLLHUP) != 0 else {
            throw TestPipeError.pollFailed
        }
        guard let chunk = try handle.read(upToCount: count - result.count),
              !chunk.isEmpty else {
            throw ClientError.unexpectedEOF
        }
        result.append(chunk)
    }
    return result
}

private func readFrameSync(_ handle: FileHandle) throws -> RivetFrame {
    let header = try readExactly(handle, count: 18)
    let length =
        UInt32(header[14]) |
        (UInt32(header[15]) << 8) |
        (UInt32(header[16]) << 16) |
        (UInt32(header[17]) << 24)
    let payload = try readExactly(handle, count: Int(length))
    var complete = header
    complete.append(payload)
    return try decodeRivetFrame(complete)
}

private func readFrame(_ handle: FileHandle) async throws -> RivetFrame {
    try await withCheckedThrowingContinuation { continuation in
        DispatchQueue.global(qos: .userInitiated).async {
            continuation.resume(with: Result { try readFrameSync(handle) })
        }
    }
}

private func writeFrame(_ frame: RivetFrame, to handle: FileHandle) throws {
    try handle.write(contentsOf: encodeRivetFrame(frame))
}

private func requestName(_ frame: RivetFrame) throws -> String {
    guard frame.type == .request,
          case .list(let fields) = try decodeRivetValue(frame.payload),
          let first = fields.first,
          case .string(let name) = first else {
        throw ClientError.unexpectedMessage(frame.type)
    }
    return name
}

private func makeClientHarness(maxPendingRequests: Int = 1024) throws -> ClientHarness {
    let backendToClient = Pipe()
    let clientToBackend = Pipe()

    let helloPayload = try encodeRivetValue(
        .list([.string("rivet"), .int64(Int64(rivetProtocolVersion))])
    )
    try writeFrame(
        RivetFrame(type: .hello, id: 0, payload: helloPayload),
        to: backendToClient.fileHandleForWriting
    )

    let client = RivetClient(
        input: backendToClient.fileHandleForReading,
        output: clientToBackend.fileHandleForWriting,
        maxPendingRequests: maxPendingRequests
    )
    try client.start()

    return ClientHarness(
        client: client,
        backendInput: clientToBackend.fileHandleForReading,
        backendOutput: backendToClient.fileHandleForWriting
    )
}

@Test func pendingRequestLimitRejectsBeforeWritingAndReleasesOnCompletion() async throws {
    let harness = try makeClientHarness(maxPendingRequests: 1)
    defer { harness.close() }

    let firstTask = Task {
        try await harness.client.call("first-pending")
    }
    let firstRequest = try await readFrame(harness.backendInput)
    #expect(try requestName(firstRequest) == "first-pending")

    do {
        _ = try await harness.client.call("rejected-over-limit")
        Issue.record("native pending request limit accepted a second request")
    } catch ClientError.tooManyPendingRequests(let limit) {
        #expect(limit == 1)
    } catch {
        Issue.record("unexpected pending-limit error: \(error)")
    }

    try writeFrame(
        RivetFrame(
            type: .response,
            id: firstRequest.id,
            payload: try encodeRivetValue(.int64(1))
        ),
        to: harness.backendOutput
    )
    #expect(try await firstTask.value == .int64(1))

    let nextTask = Task {
        try await harness.client.call("after-release")
    }
    let nextRequest = try await readFrame(harness.backendInput)
    #expect(try requestName(nextRequest) == "after-release")
    try writeFrame(
        RivetFrame(
            type: .response,
            id: nextRequest.id,
            payload: try encodeRivetValue(.int64(2))
        ),
        to: harness.backendOutput
    )
    #expect(try await nextTask.value == .int64(2))
}

@Test func preCancelledCallDoesNotLeakRequest() async throws {
    let harness = try makeClientHarness()
    defer { harness.close() }

    let ready = AsyncGate()
    let gate = AsyncGate()
    let cancelledTask = Task {
        await ready.open()
        await gate.wait()
        return try await harness.client.call("cancelled-before-send")
    }
    await ready.wait()
    cancelledTask.cancel()
    await gate.open()

    let normalTask = Task {
        try await harness.client.call("normal-after-cancel")
    }

    var request = try await readFrame(harness.backendInput)
    var name = try requestName(request)
    if name != "normal-after-cancel" {
        Issue.record("pre-cancelled call leaked Request \(name)")
        try writeFrame(
            RivetFrame(
                type: .error,
                id: request.id,
                payload: try encodeRivetValue(.string("leaked cancelled request"))
            ),
            to: harness.backendOutput
        )
        request = try await readFrame(harness.backendInput)
        name = try requestName(request)
    }

    #expect(request.type == .request)
    #expect(name == "normal-after-cancel")

    try writeFrame(
        RivetFrame(
            type: .response,
            id: request.id,
            payload: try encodeRivetValue(.int64(42))
        ),
        to: harness.backendOutput
    )

    let normalResult = try await normalTask.value
    #expect(normalResult == .int64(42))
    do {
        _ = try await cancelledTask.value
        Issue.record("pre-cancelled Rivet call unexpectedly succeeded")
    } catch {
        #expect(error is CancellationError)
    }
}

@Test func cancellationCannotOvertakeSubmittedRequest() async throws {
    let harness = try makeClientHarness()
    defer { harness.close() }

    let task = Task {
        try await harness.client.call("cancel-after-send")
    }

    let request = try await readFrame(harness.backendInput)
    #expect(request.type == .request)
    #expect(try requestName(request) == "cancel-after-send")

    task.cancel()
    let cancel = try await readFrame(harness.backendInput)
    #expect(cancel.type == .cancel)
    #expect(cancel.id == request.id)
    #expect(cancel.payload.isEmpty)

    try writeFrame(
        RivetFrame(
            type: .error,
            id: request.id,
            payload: try encodeRivetValue(.string("request cancelled"))
        ),
        to: harness.backendOutput
    )

    do {
        _ = try await task.value
        Issue.record("cancelled Rivet call unexpectedly succeeded")
    } catch {
        #expect(String(describing: error) == "request cancelled")
    }
}

@Test func responseDeadlineReleasesPendingSlotAndIgnoresLateReply() async throws {
    let harness = try makeClientHarness(maxPendingRequests: 1)
    defer { harness.close() }
    let task = Task {
        try await harness.client.call("deadline", responseTimeout: .milliseconds(50))
    }
    let request = try await readFrame(harness.backendInput)
    #expect(try requestName(request) == "deadline")
    let cancel = try await readFrame(harness.backendInput)
    #expect(cancel.type == .cancel)
    #expect(cancel.id == request.id)
    do {
        _ = try await task.value
        Issue.record("deadline unexpectedly succeeded")
    } catch {
        #expect(error as? RivetRPCResponseTimeout == .elapsed)
    }
    let next = Task { try await harness.client.call("next") }
    let nextRequest = try await readFrame(harness.backendInput)
    #expect(nextRequest.id != request.id)
    try writeFrame(RivetFrame(type: .response, id: request.id,
                              payload: try encodeRivetValue(.int64(99))), to: harness.backendOutput)
    try writeFrame(RivetFrame(type: .response, id: nextRequest.id,
                              payload: try encodeRivetValue(.int64(2))), to: harness.backendOutput)
    #expect(try await next.value == .int64(2))
}

@Test func nonpositiveResponseDeadlineIsRejected() async throws {
    let harness = try makeClientHarness()
    defer { harness.close() }
    do {
        _ = try await harness.client.call("invalid", responseTimeout: .zero)
        Issue.record("zero deadline accepted")
    } catch {
        #expect(error as? RivetRPCResponseTimeout == .invalidDuration)
    }
}

private final class StopOnDispatch: @unchecked Sendable {
    // Assigned before the first call; never modified during dispatch.
    weak var client: RivetClient?

    func receive(_ record: RivetDiagnosticRecord) {
        if record.event == "rpc-dispatch" && record.status == "begin" {
            client?.stop()
        }
    }
}

@Test func shutdownCannotBeFollowedByRegisteredRequest() async throws {
    let backendToClient = Pipe()
    let clientToBackend = Pipe()
    let hook = StopOnDispatch()
    let client = RivetClient(
        input: backendToClient.fileHandleForReading,
        output: clientToBackend.fileHandleForWriting,
        diagnosticSink: { hook.receive($0) }
    )
    hook.client = client
    defer {
        client.stop()
        try? backendToClient.fileHandleForWriting.close()
        try? clientToBackend.fileHandleForWriting.close()
        try? clientToBackend.fileHandleForReading.close()
    }
    try writeFrame(RivetFrame(type: .hello, id: 0, payload: try encodeRivetValue(
        .list([.string("rivet"), .int64(Int64(rivetProtocolVersion))])
    )), to: backendToClient.fileHandleForWriting)
    try client.start()

    // The diagnostic hook stops the client after registration but before
    // Request serialization, giving a deterministic shutdown race.
    do {
        _ = try await client.call("must-not-be-sent")
        Issue.record("stopped request unexpectedly succeeded")
    } catch ClientError.stopped {
        // Expected.
    } catch {
        Issue.record("unexpected error: \(error)")
    }
    try clientToBackend.fileHandleForWriting.close()
    let wire = clientToBackend.fileHandleForReading.readDataToEndOfFile()
    let shutdown = try encodeRivetFrame(RivetFrame(type: .shutdown, id: 0))
    #expect(wire == shutdown)
}

@Test func responseBeforeDeadlineCompletesNormally() async throws {
    let harness = try makeClientHarness(maxPendingRequests: 1)
    defer { harness.close() }
    let task = Task {
        try await harness.client.call("fast", responseTimeout: .seconds(5))
    }
    let request = try await readFrame(harness.backendInput)
    try writeFrame(RivetFrame(type: .response, id: request.id,
                              payload: try encodeRivetValue(.int64(42))), to: harness.backendOutput)
    #expect(try await task.value == .int64(42))
    let next = Task { try await harness.client.call("next") }
    let nextRequest = try await readFrame(harness.backendInput)
    #expect(try requestName(nextRequest) == "next")
    try writeFrame(RivetFrame(type: .response, id: nextRequest.id,
                              payload: try encodeRivetValue(.int64(7))), to: harness.backendOutput)
    #expect(try await next.value == .int64(7))
}

@Test func excessiveResponseDeadlineIsRejected() async throws {
    let harness = try makeClientHarness()
    defer { harness.close() }
    do {
        _ = try await harness.client.call("invalid", responseTimeout: .seconds(86_401))
        Issue.record("excessive deadline accepted")
    } catch {
        #expect(error as? RivetRPCResponseTimeout == .invalidDuration)
    }
}

private final class StopOnCancellationDiagnostic: @unchecked Sendable {
    weak var client: RivetClient?

    func receive(_ record: RivetDiagnosticRecord) {
        if record.event == "request-cancel" {
            client?.stop()
        }
    }
}

@Test func cancellationDiagnosticCanStopClientWithoutDeadlock() async throws {
    let backendToClient = Pipe()
    let clientToBackend = Pipe()
    let hook = StopOnCancellationDiagnostic()
    let client = RivetClient(
        input: backendToClient.fileHandleForReading,
        output: clientToBackend.fileHandleForWriting,
        diagnosticSink: { hook.receive($0) }
    )
    hook.client = client
    defer {
        client.stop()
        try? backendToClient.fileHandleForWriting.close()
        try? clientToBackend.fileHandleForReading.close()
    }
    try writeFrame(RivetFrame(type: .hello, id: 0, payload: try encodeRivetValue(
        .list([.string("rivet"), .int64(Int64(rivetProtocolVersion))])
    )), to: backendToClient.fileHandleForWriting)
    try client.start()

    let task = Task { try await client.call("cancel-and-stop") }
    let request = try await readFrame(clientToBackend.fileHandleForReading)
    #expect(try requestName(request) == "cancel-and-stop")
    // Invoke explicit cancellation on a separate queue so a regression does
    // not monopolize the cooperative executor while awaiting wire frames.
    DispatchQueue.global(qos: .userInitiated).async {
        client.cancel(request.id)
    }
    let cancel = try await readFrame(clientToBackend.fileHandleForReading)
    #expect(cancel.type == .cancel)
    #expect(cancel.id == request.id)
    let shutdown = try await readFrame(clientToBackend.fileHandleForReading)
    #expect(shutdown.type == .shutdown)
    do {
        _ = try await task.value
        Issue.record("stopped request unexpectedly succeeded")
    } catch ClientError.stopped {
        // The reentrant diagnostic stopped the client and drained pending work.
    } catch {
        Issue.record("unexpected error: \(error)")
    }
}
