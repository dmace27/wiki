import Foundation

/// Reaches the real C++ code: a library for quick calls and a helper process
/// for long jobs. Both sit inside the app; environment variables override
/// their location during development.
public final class LiveTransport: Transport, @unchecked Sendable {
  private typealias Call = @convention(c) (UnsafePointer<CChar>) -> UnsafeMutablePointer<CChar>?
  private typealias Free = @convention(c) (UnsafeMutablePointer<CChar>?) -> Void
  private let library: Result<(call: Call, free: Free), EngineError>
  private let worker: URL

  public init() {
    let environment = ProcessInfo.processInfo.environment
    let contents = Bundle.main.bundleURL.appendingPathComponent("Contents")
    let path = environment["KC_SERVICE_LIB"]
      ?? contents.appendingPathComponent("Frameworks/libkc_service.dylib").path
    worker = URL(fileURLWithPath: environment["KC_WORKER"]
      ?? contents.appendingPathComponent("Helpers/kc-worker").path)
    // The Dock gives apps a bare PATH, so Homebrew's Poppler and Tesseract
    // would look missing to the engine and its helper.
    let search = environment["PATH"] ?? "/usr/bin:/bin"
    let missing = ["/opt/homebrew/bin", "/usr/local/bin"].filter { !search.split(separator: ":").map(String.init).contains($0) }
    if !missing.isEmpty { setenv("PATH", (missing + [search]).joined(separator: ":"), 1) }

    guard let handle = dlopen(path, RTLD_NOW | RTLD_LOCAL),
      let call = dlsym(handle, "kc_service_call"), let free = dlsym(handle, "kc_service_free")
    else {
      let reason = dlerror().map { String(cString: $0) } ?? "unknown error"
      library = .failure(EngineError(code: "internal", message: "The app is missing its engine. Build it again. (\(reason))"))
      return
    }
    library = .success((unsafeBitCast(call, to: Call.self), unsafeBitCast(free, to: Free.self)))
  }

  public func call(_ request: Data) throws -> Data {
    let functions = try library.get()
    guard let response = String(decoding: request, as: UTF8.self).withCString(functions.call) else {
      throw EngineError(code: "internal", message: "The engine gave no answer.")
    }
    defer { functions.free(response) }
    return Data(bytes: response, count: strlen(response))
  }

  public func run(_ method: String, _ request: Data) -> AsyncThrowingStream<Data, Error> {
    AsyncThrowingStream { continuation in
      let process = Process()
      process.executableURL = worker
      process.arguments = [method]
      // Efficiency cores where possible, so the Mac stays responsive.
      process.qualityOfService = .utility
      let input = Pipe(), output = Pipe()
      // A helper that exits before reading stdin must produce an error, not
      // terminate the entire app with SIGPIPE. Scope this to the pipe.
      guard fcntl(input.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1) != -1 else {
        continuation.finish(throwing: EngineError(code: "internal", message: "Couldn't prepare the helper input."))
        return
      }
      process.standardInput = input
      process.standardOutput = output
      process.standardError = FileHandle.nullDevice
      do { try process.run() } catch {
        continuation.finish(throwing: EngineError(code: "internal", message: "Couldn't start the helper. Build the app again."))
        return
      }
      let pid = process.processIdentifier
      // The worker leads its own process group, so its Poppler children stop too.
      continuation.onTermination = { reason in
        if case .cancelled = reason, process.isRunning, kill(-pid, SIGTERM) != 0 { process.terminate() }
      }
      Thread.detachNewThread {
        try? input.fileHandleForWriting.write(contentsOf: request)
        try? input.fileHandleForWriting.close()
        var buffer = Data()
        var finished = false
        while true {
          let chunk = output.fileHandleForReading.availableData
          if chunk.isEmpty { break }
          buffer.append(chunk)
          while let newline = buffer.firstIndex(of: 0x0A) {
            let line = Data(buffer[buffer.startIndex..<newline])
            buffer.removeSubrange(buffer.startIndex...newline)
            if line.isEmpty { continue }
            if line.starts(with: Data(#"{"event":"done""#.utf8)) || line.range(of: Data(#""event":"done""#.utf8)) != nil
              || line.range(of: Data(#""event":"error""#.utf8)) != nil { finished = true }
            continuation.yield(line)
          }
        }
        process.waitUntilExit()
        // A crash or an outside kill leaves no final event; never report that as success.
        continuation.finish(throwing: finished ? nil : EngineError(
          code: "internal", message: "The helper stopped early. Try starting the job again."))
      }
    }
  }
}
