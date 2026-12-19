import Foundation

/// Pure wire-frame builder for the Harmony Hub HBus WebSocket protocol (`:8088`).
public enum HBusFrameBuilder {
    public enum ButtonStatus: String, Equatable, Sendable {
        case press = "press"
        case hold = "hold"
        case release = "release"
        case fire = "fire"
    }

    /// Formats the inner `action` JSON string used in HBus button commands:
    /// `{"command":"<commandName>","type":"IRCommand","deviceId":"<deviceId>"}`
    public static func makeIRActionString(deviceId: String, commandName: String) -> String {
        let escapedCmd = escapeJSONString(commandName)
        let escapedDev = escapeJSONString(deviceId)
        return #"{"command":"\#(escapedCmd)","type":"IRCommand","deviceId":"\#(escapedDev)"}"#
    }

    /// Builds an HBus `vnd.logitech.harmony/vnd.logitech.harmony.engine?holdAction` frame
    /// matching `HBusWebSocketClient.kt` (`press` -> `hold` -> `release`).
    public static func makeHoldActionFrame(
        hubId: String,
        requestId: String,
        deviceId: String,
        commandName: String,
        status: ButtonStatus,
        timestampMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000)
    ) -> String {
        let actionJson = makeIRActionString(deviceId: deviceId, commandName: commandName)
        let envelope: [String: Any] = [
            "hubId": hubId.isEmpty ? "0" : hubId,
            "timeout": 30,
            "hbus": [
                "cmd": "vnd.logitech.harmony/vnd.logitech.harmony.engine?holdAction",
                "id": requestId,
                "params": [
                    "action": actionJson,
                    "status": status.rawValue,
                    "timestamp": String(timestampMs)
                ]
            ]
        ]
        return serializeJSON(envelope)
    }

    /// Builds an HBus `control.button?<press|hold|release|fire>` frame (`docs/PROTOCOLS.md` §4).
    public static func makeControlButtonFrame(
        hubId: String,
        requestId: String,
        status: ButtonStatus,
        deviceId: String,
        commandName: String,
        timestampMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000)
    ) -> String {
        let actionJson = makeIRActionString(deviceId: deviceId, commandName: commandName)
        let envelope: [String: Any] = [
            "hubId": hubId.isEmpty ? "0" : hubId,
            "timeout": 30,
            "hbus": [
                "cmd": "control.button?\(status.rawValue)",
                "id": requestId,
                "params": [
                    "action": actionJson,
                    "status": status.rawValue,
                    "timestamp": String(timestampMs)
                ]
            ]
        ]
        return serializeJSON(envelope)
    }

    /// Builds an HBus `connect.statedigest?get` request frame.
    public static func makeStateDigestFrame(hubId: String, requestId: String) -> String {
        let envelope: [String: Any] = [
            "hubId": hubId.isEmpty ? "0" : hubId,
            "timeout": 30,
            "hbus": [
                "cmd": "connect.statedigest?get",
                "id": requestId,
                "params": [
                    "format": "json"
                ]
            ]
        ]
        return serializeJSON(envelope)
    }

    /// Builds a `harmony.engine?setsleeptimer` request frame. `seconds` is the interval to the end of the
    /// hub's sleep timer; `-1` cancels it (matches `HBusWebSocketClient.kt`).
    public static func makeSleepTimerFrame(hubId: String, requestId: String, seconds: Int) -> String {
        let envelope: [String: Any] = [
            "hubId": hubId.isEmpty ? "0" : hubId,
            "timeout": 30,
            "hbus": [
                "cmd": "harmony.engine?setsleeptimer",
                "id": requestId,
                "params": ["interval": seconds]
            ]
        ]
        return serializeJSON(envelope)
    }

    /// Generates a deterministic sequence of HBus frames for a press/hold/release cycle, used by unit tests
    /// and the live WebSocket client.
    public static func makeHoldSequence(
        hubId: String,
        deviceId: String,
        commandName: String,
        holdBeatCount: Int,
        baseRequestId: Int = 100,
        baseTimestampMs: Int64 = 1_700_000_000_000
    ) -> [String] {
        var frames: [String] = []
        var reqId = baseRequestId
        var ts = baseTimestampMs

        // 1. Initial press on finger-down
        frames.append(
            makeHoldActionFrame(
                hubId: hubId,
                requestId: String(reqId),
                deviceId: deviceId,
                commandName: commandName,
                status: .press,
                timestampMs: ts
            )
        )

        // 2. Zero or more hold heartbeats every 200 ms
        for _ in 0..<max(0, holdBeatCount) {
            reqId += 1
            ts += 200
            frames.append(
                makeHoldActionFrame(
                    hubId: hubId,
                    requestId: String(reqId),
                    deviceId: deviceId,
                    commandName: commandName,
                    status: .hold,
                    timestampMs: ts
                )
            )
        }

        // 3. Release on finger-up
        reqId += 1
        ts += 50
        frames.append(
            makeHoldActionFrame(
                hubId: hubId,
                requestId: String(reqId),
                deviceId: deviceId,
                commandName: commandName,
                status: .release,
                timestampMs: ts
            )
        )
        return frames
    }

    /// Generates a new alphanumeric hold ID (8-40 chars) for `/api/ir-send` HTTP hold leases.
    public static func newHoldId() -> String {
        let chars = Array("0123456789abcdefghijklmnopqrstuvwxyz")
        return String((0..<16).map { _ in chars.randomElement()! })
    }

    private static func escapeJSONString(_ str: String) -> String {
        str
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
    }

    private static func serializeJSON(_ dict: [String: Any]) -> String {
        guard let data = try? JSONSerialization.data(withJSONObject: dict, options: [.sortedKeys]),
              let text = String(data: data, encoding: .utf8) else {
            return "{}"
        }
        return text
    }
}

/// The hub's sleep timer as its state digest publishes it. The end is on the hub's clock, so it is held as
/// seconds remaining when the digest was made.
public struct HBusSleepTimer: Equatable, Sendable {
    public let timerId: Int
    public let secondsRemaining: Int

    public init(timerId: Int, secondsRemaining: Int) {
        self.timerId = timerId
        self.secondsRemaining = secondsRemaining
    }

    public var isRunning: Bool { timerId != -1 && secondsRemaining > 0 }

    /// `sleepTimerId` is -1 when no timer is set. A timer id without an end time or the hub's clock cannot
    /// be turned into a time left, so it is `nil` (unknown), never "off".
    public static func fromDigest(timerId: Int?, endEpochSeconds: Double?, hubEpochSeconds: Double?) -> HBusSleepTimer? {
        guard let timerId = timerId else { return nil }
        if timerId == -1 { return HBusSleepTimer(timerId: -1, secondsRemaining: 0) }
        guard let end = endEpochSeconds, let now = hubEpochSeconds else { return nil }
        return HBusSleepTimer(timerId: timerId, secondsRemaining: max(0, Int(end - now)))
    }
}

/// Event pushed over HBus WebSocket (`connect.stateDigest?notify` or `connect.statedigest?get`).
public struct HBusStateDigestEvent: Equatable, Sendable {
    public let activityId: String
    public let activityStatus: Int
    public let stateVersion: Int?
    /// `nil` when the digest says nothing usable about the timer.
    public let sleepTimer: HBusSleepTimer?

    public init(activityId: String, activityStatus: Int, stateVersion: Int?, sleepTimer: HBusSleepTimer? = nil) {
        self.activityId = activityId
        self.activityStatus = activityStatus
        self.stateVersion = stateVersion
        self.sleepTimer = sleepTimer
    }

    public static func parse(from rawText: String) -> HBusStateDigestEvent? {
        guard let data = rawText.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let dataObj = root["data"] as? [String: Any],
              let activityId = HubConfigParser.stringValue(dataObj["activityId"]),
              !activityId.isEmpty else {
            return nil
        }
        let status = HubConfigParser.intValue(dataObj["activityStatus"]) ?? 0
        let version = HubConfigParser.intValue(dataObj["stateVersion"])
        let timer = HBusSleepTimer.fromDigest(
            timerId: HubConfigParser.intValue(dataObj["sleepTimerId"]),
            endEpochSeconds: HubConfigParser.stringValue(dataObj["sleepTimerValue"]).flatMap { Double($0) },
            hubEpochSeconds: HubConfigParser.stringValue(dataObj["time"]).flatMap { Double($0) }
        )
        return HBusStateDigestEvent(activityId: activityId, activityStatus: status, stateVersion: version, sleepTimer: timer)
    }
}

/// What the hub answered to `harmony.engine?setsleeptimer`.
public enum HBusSleepTimerResult: Equatable, Sendable {
    case accepted
    /// The engine refused, in its own words (for example "Activity is not running").
    case refused(String)
    /// No reply came: the socket was down, or the hub didn't answer in time.
    case noAnswer
}

extension HBusSleepTimerResult {
    /// The engine answers 200 and puts a refusal in `data.error.msg` ("Activity is not running",
    /// "Timer is not set"); any other code is a refusal too.
    static func parse(reply: [String: Any]) -> HBusSleepTimerResult {
        let code = HubConfigParser.intValue(reply["code"]) ?? 200
        let data = reply["data"] as? [String: Any]
        let inner = (data?["error"] as? [String: Any]).flatMap { HubConfigParser.stringValue($0["msg"]) }
        if let message = inner, !message.isEmpty { return .refused(message) }
        if code != 200 {
            let message = HubConfigParser.stringValue(reply["msg"]) ?? ""
            return .refused(message.isEmpty ? "The hub refused the sleep timer (code \(code))" : message)
        }
        return .accepted
    }
}

/// Direct LAN WebSocket client to the hub's HBus engine (`<hub-ip>:8088`) using `URLSessionWebSocketTask`.
@MainActor
public final class HBusWebSocketClient {
    public enum ConnectionState: Equatable, Sendable {
        case disconnected
        case connecting
        case connected
        case error(String)
    }

    private let session: URLSession
    private var webSocketTask: URLSessionWebSocketTask?
    private var receiveTask: Task<Void, Never>?
    private var pingTask: Task<Void, Never>?
    private var holdTask: Task<Void, Never>?
    private var activeHoldTarget: (deviceId: String, commandName: String)?
    private var requestIdCounter: Int = 100
    private var hubId: String = "0"
    private var pendingReplies: [String: CheckedContinuation<[String: Any]?, Never>] = [:]

    public private(set) var connectionState: ConnectionState = .disconnected {
        didSet {
            onConnectionStateChange?(connectionState)
        }
    }

    public var onConnectionStateChange: ((ConnectionState) -> Void)?
    public var onStateDigest: ((HBusStateDigestEvent) -> Void)?

    public init(session: URLSession? = nil) {
        if let session = session {
            self.session = session
        } else {
            let config = URLSessionConfiguration.ephemeral
            config.timeoutIntervalForRequest = 15
            self.session = URLSession(configuration: config)
        }
    }

    public var isConnected: Bool {
        connectionState == .connected
    }

    public func connect(endpoint: HubEndpoint) {
        disconnect()
        hubId = endpoint.hubId.isEmpty ? "0" : endpoint.hubId
        if endpoint.isSimulated {
            // tools/webui-sim serves HTTP on :8787; HBus WebSocket is on real/QEMU hubs (:8088)
            connectionState = .disconnected
            return
        }
        guard let url = endpoint.hbusWsURL else {
            connectionState = .error("Invalid HBus WebSocket URL")
            return
        }
        connectionState = .connecting
        var request = URLRequest(url: url)
        request.setValue("http://sl.dhg.myharmony.com", forHTTPHeaderField: "Origin")

        let task = session.webSocketTask(with: request)
        self.webSocketTask = task
        task.resume()

        connectionState = .connected
        requestStateDigest()
        startReceiveLoop(for: task)
        startPingLoop(for: task)
    }

    public func disconnect() {
        stopButtonHold()
        failPendingReplies()
        receiveTask?.cancel()
        receiveTask = nil
        pingTask?.cancel()
        pingTask = nil
        webSocketTask?.cancel(with: .normalClosure, reason: nil)
        webSocketTask = nil
        if connectionState != .disconnected {
            connectionState = .disconnected
        }
    }

    public func requestStateDigest() {
        let reqId = nextRequestId()
        let frame = HBusFrameBuilder.makeStateDigestFrame(hubId: hubId, requestId: reqId)
        sendFrame(frame)
    }

    /// Sets the hub's sleep timer: the hub turns the running activity off after `minutes`, and keeps the
    /// timer if this app closes. A new request replaces a running timer.
    public func setSleepTimer(minutes: Int) async -> HBusSleepTimerResult {
        await sleepTimerRequest(seconds: minutes * 60)
    }

    /// Cancels the hub's sleep timer.
    public func cancelSleepTimer() async -> HBusSleepTimerResult {
        await sleepTimerRequest(seconds: -1)
    }

    /// The timer's state is in the digest: this asks for one, and `onStateDigest` carries `sleepTimer`.
    public func readSleepTimer() {
        requestStateDigest()
    }

    private func sleepTimerRequest(seconds: Int) async -> HBusSleepTimerResult {
        let reqId = nextRequestId()
        let frame = HBusFrameBuilder.makeSleepTimerFrame(hubId: hubId, requestId: reqId, seconds: seconds)
        guard let reply = await request(frame, id: reqId) else { return .noAnswer }
        return HBusSleepTimerResult.parse(reply: reply)
    }

    /// Sends a frame and waits for the reply that carries its id; `nil` when the socket is down or nothing
    /// comes back within `timeout` seconds.
    private func request(_ frame: String, id: String, timeout: TimeInterval = 8) async -> [String: Any]? {
        guard webSocketTask != nil else { return nil }
        let reply: [String: Any]? = await withCheckedContinuation { continuation in
            pendingReplies[id] = continuation
            sendFrame(frame)
            Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: UInt64(timeout * 1_000_000_000))
                self?.pendingReplies.removeValue(forKey: id)?.resume(returning: nil)
            }
        }
        return reply
    }

    private func failPendingReplies() {
        let pending = pendingReplies
        pendingReplies.removeAll()
        for continuation in pending.values { continuation.resume(returning: nil) }
    }

    private func completeReply(from text: String) {
        guard let data = text.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let id = HubConfigParser.stringValue(root["id"]),
              let continuation = pendingReplies.removeValue(forKey: id) else { return }
        continuation.resume(returning: root)
    }

    /// Starts a continuous press-and-hold session (`press` immediately, then `hold` every 200ms).
    public func startButtonHold(deviceId: String, commandName: String) {
        stopButtonHold()
        activeHoldTarget = (deviceId: deviceId, commandName: commandName)
        sendButtonFrame(deviceId: deviceId, commandName: commandName, status: .press)

        holdTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: RemoteKeyMapping.repeatIntervalMs * 1_000_000)
                if Task.isCancelled { break }
                guard let self = self else { break }
                self.sendButtonFrame(deviceId: deviceId, commandName: commandName, status: .hold)
            }
        }
    }

    /// Ends an active button hold session and sends the `release` frame.
    public func stopButtonHold() {
        holdTask?.cancel()
        holdTask = nil
        if let target = activeHoldTarget {
            activeHoldTarget = nil
            sendButtonFrame(deviceId: target.deviceId, commandName: target.commandName, status: .release)
        }
    }

    private func sendButtonFrame(deviceId: String, commandName: String, status: HBusFrameBuilder.ButtonStatus) {
        let reqId = nextRequestId()
        let frame = HBusFrameBuilder.makeHoldActionFrame(
            hubId: hubId,
            requestId: reqId,
            deviceId: deviceId,
            commandName: commandName,
            status: status
        )
        sendFrame(frame)
    }

    private func sendFrame(_ text: String) {
        guard let task = webSocketTask else { return }
        task.send(.string(text)) { [weak self] error in
            if let error = error {
                Task { @MainActor [weak self] in
                    guard let self = self, self.webSocketTask === task else { return }
                    self.stopButtonHold()
                    self.connectionState = .error(error.localizedDescription)
                }
            }
        }
    }

    private func startReceiveLoop(for task: URLSessionWebSocketTask) {
        receiveTask = Task { [weak self] in
            while !Task.isCancelled {
                do {
                    let message = try await task.receive()
                    guard let self = self, self.webSocketTask === task else { break }
                    switch message {
                    case .string(let text):
                        self.completeReply(from: text)
                        if let digest = HBusStateDigestEvent.parse(from: text) {
                            self.onStateDigest?(digest)
                        }
                    case .data(let data):
                        if let text = String(data: data, encoding: .utf8) {
                            self.completeReply(from: text)
                            if let digest = HBusStateDigestEvent.parse(from: text) {
                                self.onStateDigest?(digest)
                            }
                        }
                    @unknown default:
                        break
                    }
                } catch {
                    guard let self = self, self.webSocketTask === task else { break }
                    self.stopButtonHold()
                    self.failPendingReplies()
                    self.connectionState = .error(error.localizedDescription)
                    break
                }
            }
        }
    }

    private func startPingLoop(for task: URLSessionWebSocketTask) {
        pingTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 30 * 1_000_000_000)
                if Task.isCancelled { break }
                guard let self = self, self.webSocketTask === task else { break }
                task.sendPing { [weak self] error in
                    if let error = error {
                        Task { @MainActor [weak self] in
                            guard let self = self, self.webSocketTask === task else { return }
                            self.connectionState = .error(error.localizedDescription)
                        }
                    }
                }
            }
        }
    }

    private func nextRequestId() -> String {
        requestIdCounter += 1
        return String(requestIdCounter)
    }
}
