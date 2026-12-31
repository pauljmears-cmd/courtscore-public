// =============================================================================
//  CourtScoreApp.swift — iPhone remote for the CourtScore LED scoreboard
//
//  One file: Bluetooth link, board state, and the SwiftUI screens for
//  Tennis, Pickleball, Softball and Soccer, plus live scores, Wi-Fi, firmware updates and names.
//
//  The board keeps the score and announces it. The phone sends what happened
//  ({"cmd":"point","p":0}, {"cmd":"strike"}, {"cmd":"goal","team":1} …) and shows
//  the state the board sends back, so phone and board can never disagree.
//
//  Xcode setup
//    1. File > New > Project > iOS App (SwiftUI). Target iOS 17 or later.
//    2. Delete the generated ContentView.swift and <Name>App.swift, add this file.
//    3. Target > Info: add  "Privacy - Bluetooth Always Usage Description"
//       (NSBluetoothAlwaysUsageDescription) = "Connects to the court scoreboard".
//    4. Signing & Capabilities > + Capability > Background Modes > tick "Uses Bluetooth
//       LE accessories", so the link survives the phone being locked in your bag.
//       (Needed for the Watch: it relies on this app staying connected.)
//    5. Run on a real iPhone (the Simulator has no Bluetooth).
//    6. Target Membership: this file belongs to the iPhone target only.
//
//  Apple Watch
//    The Watch app (CourtScoreWatchApp.swift, Watch target only) sends its taps here
//    over WatchConnectivity. This app forwards them to the board over Bluetooth and
//    sends the board's score back to the Watch. The Watch never talks to the board
//    directly, so only this app needs the Bluetooth permission.
// =============================================================================
import SwiftUI
import UIKit
import UniformTypeIdentifiers
import CryptoKit
import Combine
@preconcurrency import CoreBluetooth
@preconcurrency import WatchConnectivity

// MARK: - Protocol -------------------------------------------------------------

enum CourtUUID {
    static let service = CBUUID(string: "7A1E0001-5C3B-4F7A-9E2D-1A2B3C4D5E6F")
    static let command = CBUUID(string: "7A1E0002-5C3B-4F7A-9E2D-1A2B3C4D5E6F")
    static let state   = CBUUID(string: "7A1E0003-5C3B-4F7A-9E2D-1A2B3C4D5E6F")
    static let info    = CBUUID(string: "7A1E0004-5C3B-4F7A-9E2D-1A2B3C4D5E6F")   // Wi-Fi, scans, firmware
    static let ota     = CBUUID(string: "7A1E0005-5C3B-4F7A-9E2D-1A2B3C4D5E6F")   // firmware bytes
}

/// Leagues for live scores, in display order. `bit` is the league's position on the board
/// (live.h), so new leagues can be added at the end without changing saved choices.
let liveLeagues: [(tag: String, name: String, bit: Int)] = [
    ("NFL", "NFL", 0), ("NBA", "NBA", 1), ("MLB", "MLB", 2), ("NHL", "NHL", 3),
    ("NCAAF", "College football", 4), ("NCAAB", "College basketball", 5),
    ("EPL", "Premier League", 6), ("LIGA", "La Liga", 11), ("BUND", "Bundesliga", 12),
    ("MLS", "MLS", 7), ("UCL", "Champions League", 8),
    ("ATP", "ATP tennis", 9), ("WTA", "WTA tennis", 10),
]
let allLeaguesMask = liveLeagues.reduce(0) { $0 | (1 << $1.bit) }

/// Messages on the INFO channel: {"t":"sys"...}, {"t":"scan"...}, {"t":"ota"...}
struct BoardInfo: Decodable {
    var t: String?
    // sys
    var fw: String?
    var variant: Int?
    var vn: String?
    var w: String?            // "off", "connecting", "online", "setup"
    var ssid: String?
    var ip: String?
    var ap: String?
    var lg: Int?
    var fav: String?
    var idle: Bool?
    // scan
    var nets: [WifiNet]?
    // ota
    var st: String?
    var n: Int?
    var msg: String?
    enum CodingKeys: String, CodingKey {
        case t, fw, variant = "var", vn, w, ssid, ip, ap, lg, fav, idle, nets, st, n, msg
    }
}

struct WifiNet: Decodable, Identifiable, Hashable {
    var s: String            // network name
    var r: Int               // signal (dBm)
    var l: Int               // 1 = needs a password
    var id: String { s }
}

/// Firmware update progress.
enum UpdatePhase: Equatable {
    case idle, starting, sending(Double), finishing, done, failed(String)
    var active: Bool {
        switch self { case .starting, .sending, .finishing: return true; default: return false }
    }
}

enum Sport: String, CaseIterable, Identifiable {
    case tennis, softball, soccer, pickleball
    var id: String { rawValue }
    var title: String { rawValue.capitalized }
    /// Longest name the board stores; anything wider than its space on the panel scrolls.
    var nameLength: Int { 12 }
    var sideLabels: (String, String) {
        switch self {
        case .tennis:   return ("Player 1", "Player 2")
        case .softball: return ("Visitors", "Home")
        case .soccer:   return ("Home", "Away")
        case .pickleball: return ("Team 1", "Team 2")
        }
    }
}

/// The JSON the board publishes after every change. Keys are short to fit one BLE packet.
struct BoardState: Codable, Equatable {
    // common
    var scr: String?          // "menu", "game", "gamemenu", "adjust"
    var game: String?
    var bri: Int?
    var vol: Int?
    var mute: Bool?
    var n: [String]?          // player / team names
    var bn: String?           // board name
    var id: String?           // board chip ID
    // tennis
    var sets: [[Int]]?
    var pts: [String]?
    var srv: Int?
    var tb: Bool?
    var done: Bool?
    // softball
    var inn: [[Int]]?
    var i: Int?               // inning
    var h: String?            // "top" / "bot"
    var b: Int?
    var s: Int?
    var o: Int?
    var fin: Bool?
    var max: Int?             // scheduled innings
    // soccer
    var sc: [Int]?
    var half: Int?
    var len: Int?             // minutes per half
    var add: Int?             // added minutes
    var secs: Int?            // match clock when this state was sent
    var run: Bool?
    var end: Bool?
    // pickleball
    var ps: [Int]?            // points
    var pg: [Int]?            // games won
    var pv: Int?              // side serving (0/1)
    var pn: Int?              // server number (doubles, side-out scoring)
    var call: String?         // "4-2-1"
    var to: Int?              // game to
    var bo: Int?              // best of
    var dbl: Bool?
    var rly: Bool?

    var sport: Sport? { game.flatMap(Sport.init(rawValue:)) }
    func name(_ i: Int) -> String { n?[safe: i] ?? (i == 0 ? "HOME" : "AWAY") }
}

extension Array {
    subscript(safe i: Int) -> Element? { indices.contains(i) ? self[i] : nil }
}

enum Haptics {
    static func tap()   { UIImpactFeedbackGenerator(style: .medium).impactOccurred() }
    static func error() { UINotificationFeedbackGenerator().notificationOccurred(.error) }
}

// MARK: - Bluetooth --------------------------------------------------------------

/// A scoreboard seen while scanning.
struct FoundBoard: Identifiable, Equatable {
    let id: UUID
    var name: String
    var rssi: Int
    var lastSeen: Date
}

@MainActor
final class Board: NSObject, ObservableObject {
    /// One board link for the whole app, created at launch, so the Watch works
    /// even when iOS starts this app in the background to deliver a Watch tap.
    static let shared = Board()

    enum Link: Equatable { case bluetoothOff, scanning, connecting, connected }

    @Published private(set) var link: Link = .bluetoothOff { didSet { pushToWatch() } }
    @Published private(set) var state = BoardState() { didSet { pushToWatch() } }
    @Published private(set) var stateTime = Date()      // when `state` arrived (for the soccer clock)
    @Published private(set) var found: [FoundBoard] = []  // nearby boards, strongest signal first
    @Published var showPicker = false
    @Published private(set) var boardName = "" { didSet { pushToWatch() } }
    @Published private(set) var sys = BoardInfo()             // Wi-Fi, firmware and live-score settings
    @Published private(set) var networks: [WifiNet] = []      // last Wi-Fi scan from the board
    @Published private(set) var update: UpdatePhase = .idle

    private let watch = WatchRelay()

    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?                 // the board we use (connected or pending)
    private var known: [UUID: CBPeripheral] = [:]         // every board seen, so we can connect to it
    private var commandChar: CBCharacteristic?
    private var stateChar: CBCharacteristic?
    private var infoChar: CBCharacteristic?
    private var otaChar: CBCharacteristic?
    private var awaitingRead = false
    private var awaitingInfoRead = false
    // firmware update
    private var fwData = Data()
    private var fwSent = 0, fwAcked = 0, fwChunk = 180
    private var fwLastHeard = Date()
    private var fwWatchdog: Task<Void, Never>?
    private let fwWindow = 8192                                // bytes in flight before waiting for an ack
    private let savedIDKey = "CourtScoreBoardID"
    private let savedNameKey = "CourtScoreBoardName"

    /// The board this phone has chosen. The app only ever connects to this one.
    var chosenID: UUID? { UserDefaults.standard.string(forKey: savedIDKey).flatMap(UUID.init(uuidString:)) }

    override init() {
        super.init()
        boardName = UserDefaults.standard.string(forKey: savedNameKey) ?? ""
        central = CBCentralManager(delegate: self, queue: .main)
        watch.board = self
    }

    /// Send the latest score and link status to the Watch.
    func pushToWatch() {
        watch.push(state: state, time: stateTime, link: link, name: boardName)
    }

    /// Send one command, e.g. send("point", ["p": 0]).
    func send(_ cmd: String, _ extra: [String: Any] = [:], haptic: Bool = true) {
        var body = extra
        body["cmd"] = cmd
        guard link == .connected, let p = peripheral, let c = commandChar,
              let data = try? JSONSerialization.data(withJSONObject: body) else {
            if haptic { Haptics.error() }
            return
        }
        p.writeValue(data, for: c, type: .withResponse)
        if haptic { Haptics.tap() }
    }

    /// Use this board from now on.
    func choose(_ b: FoundBoard) {
        guard let p = known[b.id] else { return }
        showPicker = false
        if b.id == peripheral?.identifier, link == .connected { return }       // already using it
        if let old = peripheral, old.identifier != b.id {
            central.cancelPeripheralConnection(old)
            commandChar = nil; stateChar = nil
            state = BoardState()
        }
        UserDefaults.standard.set(b.id.uuidString, forKey: savedIDKey)
        setName(b.name)
        connect(p)
    }

    /// Let go of the current board and show the picker.
    func findAnotherBoard() {
        if let p = peripheral { central.cancelPeripheralConnection(p) }
        UserDefaults.standard.removeObject(forKey: savedIDKey)
        peripheral = nil; commandChar = nil; stateChar = nil
        state = BoardState()
        setName("")
        found.removeAll()
        showPicker = true
        scan()
    }

    /// Rename the connected board (stored on the board). Empty = back to its chip-ID name.
    func renameBoard(_ name: String) {
        send("boardname", ["name": name])
    }

    /// Scan while the picker is open, so free boards show up even when we're connected.
    func pickerAppeared() { scan() }
    func pickerClosed() { if link == .connected { central.stopScan() } }

    /// Forget boards not heard from for a while (switched off, or taken by another phone).
    func pruneStale() {
        let cutoff = Date().addingTimeInterval(-6)
        found.removeAll { $0.lastSeen < cutoff && $0.id != peripheral?.identifier }
    }

    // ---- internals ----
    private func setName(_ n: String) {
        boardName = n
        UserDefaults.standard.set(n, forKey: savedNameKey)
    }

    private func scan() {
        guard central.state == .poweredOn, !central.isScanning else { return }
        if peripheral == nil { link = .scanning }
        central.scanForPeripherals(withServices: [CourtUUID.service],
                                   options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
    }

    private func connect(_ p: CBPeripheral) {
        peripheral = p
        p.delegate = self
        link = .connecting
        central.connect(p)            // waits patiently if the board is off or out of range
    }

    fileprivate func powerChanged(_ s: CBManagerState) {
        guard s == .poweredOn else { link = .bluetoothOff; return }
        if let id = chosenID, let p = central.retrievePeripherals(withIdentifiers: [id]).first {
            known[id] = p
            connect(p)
        } else if chosenID == nil {
            showPicker = true
        }
        scan()
    }

    fileprivate func discovered(_ p: CBPeripheral, name: String?, rssi: Int) {
        known[p.identifier] = p
        let label = name ?? p.name ?? "CourtScore"
        if let i = found.firstIndex(where: { $0.id == p.identifier }) {
            found[i].name = label
            if rssi < 0 { found[i].rssi = rssi }
            found[i].lastSeen = Date()
        } else {
            found.append(FoundBoard(id: p.identifier, name: label, rssi: rssi < 0 ? rssi : -99, lastSeen: Date()))
        }
        found.sort { $0.rssi > $1.rssi }
        // Only ever connect on our own to the board this phone chose.
        if p.identifier == chosenID, link != .connected, peripheral?.identifier != p.identifier {
            setName(label)
            connect(p)
        }
    }

    fileprivate func didConnect(_ p: CBPeripheral) {
        central.stopScan()
        p.discoverServices([CourtUUID.service])
    }

    fileprivate func didDisconnect(_ p: CBPeripheral) {
        guard p.identifier == peripheral?.identifier else { return }   // an old board we left
        commandChar = nil; stateChar = nil; infoChar = nil; otaChar = nil
        link = .connecting
        central.connect(p)            // reconnects by itself when back in range
        scan()                        // keeps the picker list fresh meanwhile
    }

    fileprivate func foundServices(_ p: CBPeripheral) {
        guard let svc = p.services?.first(where: { $0.uuid == CourtUUID.service }) else { return }
        p.discoverCharacteristics([CourtUUID.command, CourtUUID.state, CourtUUID.info, CourtUUID.ota], for: svc)
    }

    fileprivate func foundCharacteristics(_ p: CBPeripheral, _ svc: CBService) {
        for ch in svc.characteristics ?? [] {
            if ch.uuid == CourtUUID.command { commandChar = ch }
            if ch.uuid == CourtUUID.state {
                stateChar = ch
                p.setNotifyValue(true, for: ch)
                awaitingRead = true
                p.readValue(for: ch)  // current score straight away
            }
            if ch.uuid == CourtUUID.info {
                infoChar = ch
                p.setNotifyValue(true, for: ch)
                awaitingInfoRead = true
                p.readValue(for: ch)  // Wi-Fi + firmware status
            }
            if ch.uuid == CourtUUID.ota { otaChar = ch }
        }
        if commandChar != nil { link = .connected }
    }

    /// Ask the board for its full current state (a read always returns the whole value).
    func refreshState() {
        guard link == .connected, let p = peripheral, let ch = stateChar else { return }
        awaitingRead = true
        p.readValue(for: ch)
    }

    fileprivate func received(_ p: CBPeripheral, _ ch: CBCharacteristic) {
        if ch.uuid == CourtUUID.info, let data = ch.value { receivedInfo(p, ch, data); return }
        guard ch.uuid == CourtUUID.state, let data = ch.value else { return }
        let wasRead = awaitingRead
        awaitingRead = false
        if let s = try? JSONDecoder().decode(BoardState.self, from: data), s.game != nil {
            stateTime = Date()
            state = s
            if let bn = s.bn, bn != boardName { setName(bn) }   // picks up renames
        } else if !wasRead {
            // A long state (e.g. many innings) can be cut off in a notification.
            // A read always returns the whole value, so fetch it that way.
            awaitingRead = true
            p.readValue(for: ch)
        }
    }
}

// MARK: Wi-Fi, live scores and firmware updates
extension Board {
    fileprivate func receivedInfo(_ p: CBPeripheral, _ ch: CBCharacteristic, _ data: Data) {
        let wasRead = awaitingInfoRead
        awaitingInfoRead = false
        guard let info = try? JSONDecoder().decode(BoardInfo.self, from: data) else {
            // Longer messages (a Wi-Fi scan) get cut off in a notification; a read returns all of it.
            if !wasRead { awaitingInfoRead = true; p.readValue(for: ch) }
            return
        }
        switch info.t {
        case "sys" where info.fw != nil: sys = info
        case "scan": networks = (info.nets ?? []).sorted { $0.r > $1.r }
        case "ota": updateMessage(info)
        default: break
        }
    }

    func requestInfo() {
        guard link == .connected, let p = peripheral, let ch = infoChar else { return }
        awaitingInfoRead = true
        p.readValue(for: ch)
    }

    func scanWifi() { networks = []; send("wifiscan", haptic: false) }
    func joinWifi(_ ssid: String, password: String) { send("wifi", ["ssid": ssid, "pass": password]) }
    func forgetWifi() { send("wififorget") }

    func setLive(leagues: Int, favourites: String, idle: Bool) {
        send("liveconf", ["lg": leagues, "fav": favourites, "idle": idle])
    }

    // ---- firmware update over Bluetooth ----
    /// Sends a CourtScore .bin to the board. `variant`: 0 = indoor screen, 1 = outdoor screen.
    func installFirmware(_ data: Data, variant: Int) {
        guard link == .connected, let p = peripheral, otaChar != nil else { update = .failed("Not connected to a scoreboard."); return }
        guard data.count > 100_000, data.count <= 0x300000, data.first == 0xE9 else {
            update = .failed("That file isn't CourtScore firmware. Pick the .bin from Sketch → Export Compiled Binary.")
            return
        }
        fwData = data; fwSent = 0; fwAcked = 0
        fwChunk = min(p.maximumWriteValueLength(for: .withoutResponse), 500)
        let md5 = Insecure.MD5.hash(data: data).map { String(format: "%02x", $0) }.joined()
        update = .starting
        fwLastHeard = Date()
        send("ota_begin", ["size": data.count, "var": variant, "md5": md5], haptic: false)
        startWatchdog()
    }

    func cancelFirmware() {
        if update.active { send("ota_abort", haptic: false) }
        fwWatchdog?.cancel()
        update = .idle
    }

    func clearUpdateStatus() { if !update.active { update = .idle } }

    private func updateMessage(_ m: BoardInfo) {
        fwLastHeard = Date()
        switch m.st {
        case "ready":
            update = .sending(0)
            pumpFirmware()
        case "ack":
            fwAcked = m.n ?? fwAcked
            if fwAcked >= fwData.count {
                update = .finishing
                send("ota_end", haptic: false)
            } else {
                update = .sending(Double(fwAcked) / Double(max(fwData.count, 1)))
                pumpFirmware()
            }
        case "done":
            fwWatchdog?.cancel()
            update = .done                       // the board restarts and the app reconnects by itself
        case "err":
            fwWatchdog?.cancel()
            update = .failed(m.msg ?? "The board rejected the update.")
        default: break
        }
    }

    fileprivate func pumpFirmware() {
        guard case .sending = update, let p = peripheral, let c = otaChar else { return }
        let windowEnd = min(fwAcked + fwWindow, fwData.count)
        while fwSent < windowEnd && p.canSendWriteWithoutResponse {
            let end = min(fwSent + fwChunk, windowEnd)
            p.writeValue(fwData.subdata(in: fwSent..<end), for: c, type: .withoutResponse)
            fwSent = end
        }
    }

    private func startWatchdog() {
        fwWatchdog?.cancel()
        fwWatchdog = Task { @MainActor in
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(2))
                guard update.active else { return }
                if link != .connected || Date().timeIntervalSince(fwLastHeard) > 15 {
                    send("ota_abort", haptic: false)
                    update = .failed("The board stopped responding. Keep the phone close to it and try again.")
                    return
                }
            }
        }
    }
}

extension Board: CBCentralManagerDelegate, CBPeripheralDelegate {
    nonisolated func centralManagerDidUpdateState(_ c: CBCentralManager) {
        let s = c.state
        MainActor.assumeIsolated { powerChanged(s) }
    }
    nonisolated func centralManager(_ c: CBCentralManager, didDiscover p: CBPeripheral,
                                    advertisementData: [String: Any], rssi: NSNumber) {
        let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String
        let r = rssi.intValue
        MainActor.assumeIsolated { discovered(p, name: name, rssi: r) }
    }
    nonisolated func centralManager(_ c: CBCentralManager, didConnect p: CBPeripheral) {
        MainActor.assumeIsolated { didConnect(p) }
    }
    nonisolated func centralManager(_ c: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        MainActor.assumeIsolated { didDisconnect(p) }
    }
    nonisolated func centralManager(_ c: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        MainActor.assumeIsolated { didDisconnect(p) }
    }
    nonisolated func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        MainActor.assumeIsolated { foundServices(p) }
    }
    nonisolated func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor svc: CBService, error: Error?) {
        MainActor.assumeIsolated { foundCharacteristics(p, svc) }
    }
    nonisolated func peripheral(_ p: CBPeripheral, didUpdateValueFor ch: CBCharacteristic, error: Error?) {
        MainActor.assumeIsolated { received(p, ch) }
    }
    nonisolated func peripheralIsReady(toSendWriteWithoutResponse p: CBPeripheral) {
        MainActor.assumeIsolated { pumpFirmware() }
    }
}

// MARK: - Apple Watch relay ------------------------------------------------------------

/// Passes Watch taps to the board, and the board's state to the Watch.
@MainActor
final class WatchRelay: NSObject, WCSessionDelegate {
    weak var board: Board?

    override init() {
        super.init()
        if WCSession.isSupported() {
            WCSession.default.delegate = self
            WCSession.default.activate()
        }
    }

    func push(state: BoardState, time: Date, link: Board.Link, name: String) {
        guard WCSession.isSupported() else { return }
        let session = WCSession.default
        guard session.activationState == .activated, session.isPaired, session.isWatchAppInstalled,
              let data = try? JSONEncoder().encode(state) else { return }
        let linkName: String
        switch link {
        case .bluetoothOff: linkName = "off"
        case .scanning:     linkName = "scanning"
        case .connecting:   linkName = "connecting"
        case .connected:    linkName = "connected"
        }
        let msg: [String: Any] = ["state": data, "t": time.timeIntervalSince1970, "link": linkName, "name": name]
        try? session.updateApplicationContext(msg)          // latest state, delivered whenever the Watch app opens
        if session.isReachable {                            // and straight away if it is open now
            session.sendMessage(msg, replyHandler: nil, errorHandler: nil)
        }
    }

    private func handle(_ data: Data) {
        guard var body = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let cmd = body["cmd"] as? String else { return }
        body.removeValue(forKey: "cmd")
        if cmd == "sync" {                       // Watch opened: send it the current score
            board?.pushToWatch()
            board?.refreshState()
            return
        }
        board?.send(cmd, body, haptic: false)
        // If iOS woke this app in the background just to pass on the tap, the board's
        // update notification can be missed. Read the new state directly as well.
        Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(350))
            self.board?.refreshState()
        }
    }

    nonisolated func session(_ s: WCSession, didReceiveMessage message: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: message) else { return }
        Task { @MainActor in self.handle(data) }
    }
    nonisolated func session(_ s: WCSession, activationDidCompleteWith state: WCSessionActivationState, error: Error?) {
        Task { @MainActor in self.board?.pushToWatch() }
    }
    nonisolated func sessionReachabilityDidChange(_ s: WCSession) {
        Task { @MainActor in self.board?.pushToWatch() }
    }
    nonisolated func sessionDidBecomeInactive(_ s: WCSession) {}
    nonisolated func sessionDidDeactivate(_ s: WCSession) { WCSession.default.activate() }   // after switching watches
}

// MARK: - App ----------------------------------------------------------------------

/// Creates the board link at launch, including background launches caused by a Watch tap.
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        _ = Board.shared
        return true
    }
}

@main
struct CourtScoreApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate
    var body: some Scene {
        WindowGroup { ContentView() }
    }
}

struct ContentView: View {
    @ObservedObject private var board = Board.shared
    @State private var sport: Sport = .tennis
    @State private var showSettings = false
    @State private var showNames = false
    @State private var showUpdate = false

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 16) {
                    LinkBanner(board: board)

                    Picker("Game", selection: $sport) {
                        ForEach(Sport.allCases) { Text($0.title).tag($0) }
                    }
                    .pickerStyle(.segmented)

                    Group {
                        switch sport {
                        case .tennis:   TennisPanel(board: board)
                        case .softball: SoftballPanel(board: board)
                        case .soccer:   SoccerPanel(board: board)
                        case .pickleball: PicklePanel(board: board)
                        }
                    }
                    .disabled(board.link != .connected)
                    .opacity(board.link == .connected ? 1 : 0.5)
                }
                .padding()
            }
            .navigationTitle("CourtScore")
            .toolbar {
                ToolbarItemGroup(placement: .topBarTrailing) {
                    Button { showNames = true } label: { Image(systemName: "person.2") }
                    Button { showSettings = true } label: { Image(systemName: "slider.horizontal.3") }
                }
            }
            .sheet(isPresented: $showSettings) { SettingsSheet(board: board) }
            .sheet(isPresented: $showNames) { NamesSheet(board: board, sport: sport) }
            .sheet(isPresented: $board.showPicker) { BoardPickerSheet(board: board) }
            .sheet(isPresented: $showUpdate, onDismiss: { board.clearUpdateStatus() }) { UpdateSheet(board: board) }
        }
        .preferredColorScheme(.dark)
        .onAppear { UIApplication.shared.isIdleTimerDisabled = true }   // keep the screen on mid-match
        // Picking a tab switches the board; the board switching (wheel menu) moves the tab.
        .onChange(of: board.update) { _, u in if u != .idle { showUpdate = true } }
        .onChange(of: sport) { _, new in
            if board.state.sport != new { board.send("game", ["name": new.rawValue]) }
        }
        .onChange(of: board.state.game) { _, _ in
            if let s = board.state.sport, s != sport { sport = s }
        }
    }
}

// MARK: - Shared pieces ------------------------------------------------------------

struct LinkBanner: View {
    @ObservedObject var board: Board
    private var text: String {
        switch board.link {
        case .bluetoothOff: return "Bluetooth is off"
        case .scanning:     return board.chosenID == nil ? "Choose a scoreboard" : "Looking for the scoreboard…"
        case .connecting:   return board.boardName.isEmpty ? "Connecting…" : "Connecting to \(board.boardName)…"
        case .connected:    return board.boardName.isEmpty ? "Connected" : board.boardName
        }
    }
    private var color: Color {
        switch board.link {
        case .bluetoothOff: return .red
        case .scanning, .connecting: return .orange
        case .connected: return .green
        }
    }
    var body: some View {
        HStack {
            Circle().fill(color).frame(width: 10, height: 10)
            Text(text).font(.subheadline)
            Spacer()
            if board.link == .connected, board.state.scr != "game" {
                Text("Board is in its menu").font(.caption).foregroundStyle(.secondary)
            }
            Button("Change") { board.showPicker = true }.font(.caption.bold())
        }
        .padding(10)
        .background(.thinMaterial, in: RoundedRectangle(cornerRadius: 10))
    }
}

/// The black "LED" card at the top of each game.
struct ScoreCard<Content: View>: View {
    @ViewBuilder var content: Content
    var body: some View {
        VStack(spacing: 10) { content }
            .font(.system(.title2, design: .monospaced).bold())
            .padding()
            .frame(maxWidth: .infinity)
            .background(Color.black, in: RoundedRectangle(cornerRadius: 14))
            .overlay(RoundedRectangle(cornerRadius: 14).stroke(Color.gray.opacity(0.4), lineWidth: 2))
    }
}

struct ActionButton: View {
    let title: String
    var icon: String? = nil
    var color: Color = .gray
    var tall = false
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            VStack(spacing: 4) {
                if let icon { Image(systemName: icon) }
                Text(title).lineLimit(1).minimumScaleFactor(0.6)
            }
            .font(tall ? .title2.bold() : .headline)
            .frame(maxWidth: .infinity, minHeight: tall ? 90 : 48)
        }
        .buttonStyle(.borderedProminent)
        .tint(color)
    }
}

/// Undo + New with a confirmation, used by every game.
struct UndoNewRow: View {
    @ObservedObject var board: Board
    let newTitle: String
    @State private var confirmNew = false
    var body: some View {
        HStack(spacing: 10) {
            ActionButton(title: "Undo", icon: "arrow.uturn.backward") { board.send("undo") }
            ActionButton(title: newTitle, icon: "arrow.clockwise", color: .red.opacity(0.7)) { confirmNew = true }
        }
        .confirmationDialog("Start a new \(newTitle.lowercased())? The current score is cleared.",
                            isPresented: $confirmNew, titleVisibility: .visible) {
            Button(newTitle, role: .destructive) { board.send("new") }
        }
    }
}

// MARK: - Tennis -------------------------------------------------------------------

struct TennisPanel: View {
    @ObservedObject var board: Board

    var body: some View {
        let s = board.state.sport == .tennis ? board.state : BoardState()
        let sets = Array((s.sets ?? [[0, 0]]).suffix(3))
        VStack(spacing: 14) {
            ScoreCard {
                ForEach(0..<2, id: \.self) { p in
                    HStack(spacing: 12) {
                        Circle().fill(.yellow).frame(width: 9, height: 9)
                            .opacity(s.done != true && (s.srv ?? 1) == p + 1 ? 1 : 0)
                        Text(s.name(p)).foregroundStyle(.white).lineLimit(1).minimumScaleFactor(0.6)
                        Spacer()
                        ForEach(Array(sets.enumerated()), id: \.offset) { i, games in
                            Text("\(games[safe: p] ?? 0)")
                                .foregroundStyle(i == sets.count - 1 && s.done != true ? .green : .blue)
                        }
                        Text(s.done == true ? "" : (s.pts?[safe: p] ?? "0"))
                            .foregroundStyle(.orange)
                            .frame(width: 52, alignment: .trailing)
                    }
                }
                if s.tb == true { Text("TIEBREAK").font(.caption.bold()).foregroundStyle(.yellow) }
                if s.done == true { Text("MATCH OVER").font(.caption.bold()).foregroundStyle(.yellow) }
            }

            HStack(spacing: 10) {
                ActionButton(title: s.name(0), icon: "plus.circle.fill", color: .green, tall: true) {
                    board.send("point", ["p": 0])
                }
                ActionButton(title: s.name(1), icon: "plus.circle.fill", color: .blue, tall: true) {
                    board.send("point", ["p": 1])
                }
            }
            Text("Tap the player who won the point").font(.caption).foregroundStyle(.secondary)

            UndoNewRow(board: board, newTitle: "New Match")

            Menu {
                Button("Best of 3 sets") { board.send("bestof", ["n": 3]) }
                Button("Best of 5 sets") { board.send("bestof", ["n": 5]) }
            } label: {
                Label("Match format", systemImage: "list.number").frame(maxWidth: .infinity)
            }
            .buttonStyle(.bordered)
        }
    }
}

// MARK: - Pickleball ---------------------------------------------------------------

struct PicklePanel: View {
    @ObservedObject var board: Board

    var body: some View {
        let s = board.state.sport == .pickleball ? board.state : BoardState()
        let points = s.ps ?? [0, 0]
        let games = s.pg ?? [0, 0]
        let serving = s.pv ?? 0
        let bestOf = s.bo ?? 1
        let started = points != [0, 0] || games != [0, 0]

        VStack(spacing: 14) {
            ScoreCard {
                ForEach(0..<2, id: \.self) { p in
                    HStack(spacing: 12) {
                        Circle().fill(.yellow).frame(width: 9, height: 9)
                            .opacity(s.done != true && serving == p ? 1 : 0)
                        Text(s.name(p)).foregroundStyle(.white).lineLimit(1).minimumScaleFactor(0.6)
                        if s.done != true && serving == p && s.dbl == true && s.rly != true {
                            Text("S\(s.pn ?? 1)").font(.caption.monospaced().bold()).foregroundStyle(.yellow)
                        }
                        Spacer()
                        if bestOf > 1 { Text("\(games[safe: p] ?? 0)").foregroundStyle(.blue) }
                        Text(s.done == true ? "" : "\(points[safe: p] ?? 0)")
                            .foregroundStyle(.orange)
                            .frame(width: 44, alignment: .trailing)
                    }
                }
                HStack {
                    Text(s.done == true ? "MATCH OVER" : "CALL \(s.call ?? "0-0-2")")
                        .foregroundStyle(.yellow)
                    Spacer()
                    Text("TO \(s.to ?? 11)\(bestOf > 1 ? " · BEST OF \(bestOf)" : "")")
                        .foregroundStyle(.gray)
                }
                .font(.caption.monospaced().bold())
            }

            HStack(spacing: 10) {
                ActionButton(title: s.name(0), icon: "plus.circle.fill", color: .green, tall: true) {
                    board.send("rally", ["p": 0])
                }
                ActionButton(title: s.name(1), icon: "plus.circle.fill", color: .blue, tall: true) {
                    board.send("rally", ["p": 1])
                }
            }
            Text("Tap the side that won the rally. The board works out points, side outs and servers.")
                .font(.caption).foregroundStyle(.secondary).multilineTextAlignment(.center)

            UndoNewRow(board: board, newTitle: "New Match")

            HStack(spacing: 10) {
                Menu {
                    ForEach([7, 9, 11, 15, 19, 21], id: \.self) { n in
                        Button("Game to \(n)") { board.send("pickleconf", ["to": n]) }
                    }
                    Menu("Other") {
                        ForEach(Array(5...25), id: \.self) { n in
                            Button("Game to \(n)") { board.send("pickleconf", ["to": n]) }
                        }
                    }
                } label: {
                    Label("To \(s.to ?? 11)", systemImage: "flag.checkered").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
                Menu {
                    ForEach([1, 3, 5], id: \.self) { n in
                        Button(n == 1 ? "Single game" : "Best of \(n)") { board.send("pickleconf", ["bestof": n]) }
                    }
                } label: {
                    Label(bestOf == 1 ? "1 game" : "Best of \(bestOf)", systemImage: "list.number").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
            }
            HStack(spacing: 10) {
                Menu {
                    Button("Doubles") { board.send("pickleconf", ["doubles": true]) }
                    Button("Singles") { board.send("pickleconf", ["doubles": false]) }
                } label: {
                    Label(s.dbl == false ? "Singles" : "Doubles", systemImage: "person.2").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
                Menu {
                    Button("Side-out scoring (traditional)") { board.send("pickleconf", ["rally": false]) }
                    Button("Rally scoring") { board.send("pickleconf", ["rally": true]) }
                } label: {
                    Label(s.rly == true ? "Rally" : "Side-out", systemImage: "arrow.left.arrow.right").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
            }
            if !started {
                Menu {
                    Button("\(s.name(0)) serves first") { board.send("server", ["p": 0]) }
                    Button("\(s.name(1)) serves first") { board.send("server", ["p": 1]) }
                } label: {
                    Label("First serve: \(s.name(serving))", systemImage: "figure.pickleball").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
            }
        }
    }
}

// MARK: - Softball -----------------------------------------------------------------

struct SoftballPanel: View {
    @ObservedObject var board: Board

    var body: some View {
        let s = board.state.sport == .softball ? board.state : BoardState()
        let inn = s.inn ?? [[0], []]
        let inning = s.i ?? 1
        let cols = Swift.max(s.max ?? 5, inning)
        let totals = inn.map { $0.reduce(0, +) }

        VStack(spacing: 14) {
            ScoreCard {
                ScrollView(.horizontal, showsIndicators: false) {
                    Grid(horizontalSpacing: 10, verticalSpacing: 8) {
                        GridRow {
                            Text("").frame(width: 56)
                            ForEach(1...cols, id: \.self) { n in
                                Text("\(n)").font(.caption.monospaced())
                                    .foregroundStyle(n == inning && s.fin != true ? .yellow : .gray)
                            }
                            Text("R").font(.caption.monospaced().bold()).foregroundStyle(.gray)
                        }
                        ForEach(0..<2, id: \.self) { t in
                            GridRow {
                                HStack(spacing: 4) {
                                    Circle().fill(.yellow).frame(width: 6, height: 6)
                                        .opacity(s.fin != true && (s.h == "bot") == (t == 1) ? 1 : 0)
                                    Text(s.name(t)).foregroundStyle(.white).lineLimit(1).minimumScaleFactor(0.6)
                                }
                                .frame(width: 56, alignment: .leading)
                                ForEach(0..<cols, id: \.self) { k in
                                    Text(inn[safe: t]?[safe: k].map { "\($0)" } ?? "")
                                        .foregroundStyle(k + 1 == inning && (s.h == "bot") == (t == 1) ? .yellow : .white)
                                }
                                Text("\(totals[safe: t] ?? 0)").foregroundStyle(.red)
                            }
                        }
                    }
                    .font(.system(.title3, design: .monospaced).bold())
                }
                Divider().overlay(Color.gray)
                HStack {
                    Text(s.fin == true ? "FINAL" : "\(s.h == "bot" ? "▼" : "▲") \(inning)")
                        .foregroundStyle(.yellow)
                    Spacer()
                    CountLights(label: "B", count: s.b ?? 0, max: 3, color: .green)
                    CountLights(label: "S", count: s.s ?? 0, max: 2, color: .red)
                    CountLights(label: "O", count: s.o ?? 0, max: 2, color: .red)
                }
                .font(.system(.headline, design: .monospaced))
            }

            LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 10), count: 3), spacing: 10) {
                ActionButton(title: "Ball",   color: .green)  { board.send("ball") }
                ActionButton(title: "Strike", color: .red)    { board.send("strike") }
                ActionButton(title: "Foul",   color: .orange) { board.send("foul") }
                ActionButton(title: "Out",    color: .gray)   { board.send("out") }
                ActionButton(title: "Hit",    color: .teal)   { board.send("hit") }
                ActionButton(title: "Run +1", color: .blue)   { board.send("run") }
            }

            UndoNewRow(board: board, newTitle: "New Game")

            Menu {
                ForEach([3, 5, 7, 9], id: \.self) { n in
                    Button("\(n) innings") { board.send("innings", ["n": n]) }
                }
            } label: {
                Label("Innings: \(s.max ?? 5)", systemImage: "number").frame(maxWidth: .infinity)
            }
            .buttonStyle(.bordered)
        }
    }
}

struct CountLights: View {
    let label: String
    let count: Int
    let max: Int
    let color: Color
    var body: some View {
        HStack(spacing: 4) {
            Text(label).foregroundStyle(.white)
            ForEach(0..<max, id: \.self) { i in
                Circle().fill(i < count ? color : color.opacity(0.2)).frame(width: 12, height: 12)
            }
        }
        .padding(.leading, 6)
    }
}

// MARK: - Soccer -------------------------------------------------------------------

struct SoccerPanel: View {
    @ObservedObject var board: Board
    @State private var confirmHalf = false

    var body: some View {
        let s = board.state.sport == .soccer ? board.state : BoardState()
        let score = s.sc ?? [0, 0]
        let running = s.run ?? false
        let ended = s.end ?? false
        let half = s.half ?? 1
        let len = s.len ?? 45

        VStack(spacing: 14) {
            ScoreCard {
                Text(ended ? (half == 1 ? "HALF TIME" : "FULL TIME") : (half == 1 ? "1ST HALF" : "2ND HALF"))
                    .font(.caption.monospaced().bold())
                    .foregroundStyle(ended ? .red : .gray)
                HStack {
                    VStack { Text(s.name(0)).font(.headline.monospaced()).lineLimit(1).minimumScaleFactor(0.5); Text("\(score[safe: 0] ?? 0)").font(.system(size: 48, weight: .bold, design: .monospaced)).foregroundStyle(.red) }
                        .frame(maxWidth: .infinity)
                    SoccerClock(state: s, stateTime: board.stateTime)
                    VStack { Text(s.name(1)).font(.headline.monospaced()).lineLimit(1).minimumScaleFactor(0.5); Text("\(score[safe: 1] ?? 0)").font(.system(size: 48, weight: .bold, design: .monospaced)).foregroundStyle(.red) }
                        .frame(maxWidth: .infinity)
                }
                if let add = s.add, add > 0 {
                    Text("+\(add) MIN ADDED").font(.caption.monospaced()).foregroundStyle(.orange)
                }
            }

            HStack(spacing: 10) {
                ActionButton(title: "Goal \(s.name(0))", icon: "soccerball", color: .green, tall: true) {
                    board.send("goal", ["team": 0])
                }
                ActionButton(title: "Goal \(s.name(1))", icon: "soccerball", color: .blue, tall: true) {
                    board.send("goal", ["team": 1])
                }
            }

            HStack(spacing: 10) {
                ActionButton(title: running ? "Pause" : "Start",
                             icon: running ? "pause.fill" : "play.fill",
                             color: running ? .orange : .green) {
                    board.send("clock", ["act": running ? "pause" : "start"])
                }
                .disabled(ended)
                ActionButton(title: "2nd Half", icon: "forward.end.fill", color: .indigo) { confirmHalf = true }
                    .disabled(half != 1)
            }
            .confirmationDialog("Start the second half? The clock resets to \(len):00.",
                                isPresented: $confirmHalf, titleVisibility: .visible) {
                Button("Start 2nd Half") { board.send("nexthalf") }
            }

            UndoNewRow(board: board, newTitle: "New Match")

            HStack(spacing: 10) {
                Menu {
                    ForEach([20, 30, 45], id: \.self) { m in
                        Button("\(m) minute halves") { board.send("halflen", ["min": m]) }
                    }
                } label: {
                    Label("Halves: \(len) min", systemImage: "timer").frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)

                Stepper("Added \(s.add ?? 0)′",
                        onIncrement: { board.send("added", ["min": Swift.min((s.add ?? 0) + 1, 15)]) },
                        onDecrement: { board.send("added", ["min": Swift.max((s.add ?? 0) - 1, 0)]) })
                    .font(.subheadline)
            }
        }
    }
}

/// Ticks locally between updates; the board stays the official clock.
struct SoccerClock: View {
    let state: BoardState
    let stateTime: Date

    var body: some View {
        TimelineView(.periodic(from: .now, by: 1)) { ctx in
            let running = state.run ?? false
            let live = running ? Int(ctx.date.timeIntervalSince(stateTime)) : 0
            let secs = (state.secs ?? 0) + Swift.max(0, live)
            let regEnd = (state.half ?? 1) * (state.len ?? 45) * 60
            let color: Color = (state.end ?? false) ? .red
                : secs >= regEnd ? .orange
                : running ? .white : .yellow
            Text(String(format: "%02d:%02d", secs / 60, secs % 60))
                .font(.system(size: 34, weight: .bold, design: .monospaced))
                .foregroundStyle(color)
        }
    }
}

// MARK: - Sheets -------------------------------------------------------------------

struct SettingsSheet: View {
    @ObservedObject var board: Board
    @Environment(\.dismiss) private var dismiss
    @State private var brightness = 60.0
    @State private var volume = 70.0
    @State private var soundOn = true
    @State private var newName = ""
    @State private var screenType = 0
    @State private var confirmScreen = false
    @State private var pickFirmware = false
    @State private var pendingFirmware: Data?
    @State private var askScreen = false
    @State private var fileError: String?

    var body: some View {
        NavigationStack {
            Form {
                Section("Display") {
                    LabeledContent("Brightness", value: "\(Int(brightness))%")
                    Slider(value: $brightness, in: 5...100, step: 5) { editing in
                        if !editing { board.send("bright", ["v": Int(brightness)]) }
                    }
                }
                Section("Announcer") {
                    Toggle("Sound", isOn: $soundOn)
                        .onChange(of: soundOn) { _, on in
                            if on == (board.state.mute ?? false) { board.send("mute", ["on": !on]) }
                        }
                    LabeledContent("Volume", value: "\(Int(volume))%")
                    Slider(value: $volume, in: 0...100, step: 5) { editing in
                        if !editing { board.send("vol", ["v": Int(volume)]) }   // board beeps at the new level
                    }
                }
                Section {
                    LabeledContent("Status", value: board.sys.wifiText)
                    NavigationLink("Choose network") { WifiSetupView(board: board) }
                    if !(board.sys.ssid ?? "").isEmpty {
                        Button("Forget network", role: .destructive) { board.forgetWifi() }
                    }
                } header: {
                    Text("Wi-Fi")
                } footer: {
                    Text("Only needed for live scores. Scoring always works over Bluetooth. The board can join 2.4 GHz networks with a normal password.")
                }
                Section("Live scores") {
                    NavigationLink("Leagues and favourites") { LiveScoresView(board: board) }
                    Button("Show live scores now") { board.send("live", ["on": true]) }
                }
                Section {
                    LabeledContent("Firmware", value: board.sys.fw ?? "—")
                    Picker("Screen type", selection: $screenType) {
                        Text("Indoor").tag(0)
                        Text("Outdoor").tag(1)
                    }
                    .onChange(of: screenType) { _, v in if v != (board.sys.variant ?? 0) { confirmScreen = true } }
                    Button("Install firmware…") { pickFirmware = true }
                        .disabled(board.link != .connected)
                    if let fileError { Text(fileError).font(.footnote).foregroundStyle(.red) }
                } header: {
                    Text("Firmware")
                } footer: {
                    Text("In the Arduino IDE choose Sketch → Export Compiled Binary, save CourtScore.ino.bin to Files or iCloud Drive, then pick it here. Takes about a minute; keep the phone near the board.")
                }
                Section {
                    LabeledContent("Name", value: board.boardName.isEmpty ? "—" : board.boardName)
                    LabeledContent("Board ID", value: board.state.id ?? "—")
                    TextField("New name, e.g. Court 1", text: $newName)
                        .onChange(of: newName) { _, v in
                            newName = String(v.filter { $0.isLetter || $0.isNumber || $0 == " " || $0 == "-" }.prefix(20))
                        }
                    Button("Rename board") { board.renameBoard(newName); newName = "" }
                        .disabled(newName.trimmingCharacters(in: .whitespaces).isEmpty || board.link != .connected)
                    Button("Reset to default name") { board.renameBoard("") }
                        .disabled(board.link != .connected)
                } header: {
                    Text("This scoreboard")
                } footer: {
                    Text("The name is saved on the board, so every phone sees it. The ID is also on the board's INFO screen.")
                }
                Section {
                    Button("Show main menu on the board") { board.send("menu") }
                    Button("Use a different scoreboard", role: .destructive) {
                        dismiss()
                        Task { @MainActor in
                            try? await Task.sleep(for: .milliseconds(400))   // let this sheet close first
                            board.findAnotherBoard()
                        }
                    }
                }
            }
            .navigationTitle("Settings")
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
            .onAppear {
                brightness = Double(board.state.bri ?? 60)
                volume = Double(board.state.vol ?? 70)
                soundOn = !(board.state.mute ?? false)
                screenType = board.sys.variant ?? 0
                board.requestInfo()
            }
            .confirmationDialog("Switch this board to the \(screenType == 1 ? "outdoor" : "indoor") screen settings? It restarts and reconnects.",
                                isPresented: $confirmScreen, titleVisibility: .visible) {
                Button("Switch and restart") { board.send("variant", ["v": screenType]) }
                Button("Cancel", role: .cancel) { screenType = board.sys.variant ?? 0 }
            }
            .fileImporter(isPresented: $pickFirmware,
                          allowedContentTypes: [UTType(filenameExtension: "bin") ?? .data, .data]) { result in
                fileError = nil
                guard case .success(let url) = result else { return }
                let scoped = url.startAccessingSecurityScopedResource()
                defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                guard let data = try? Data(contentsOf: url) else { fileError = "Couldn't read that file."; return }
                pendingFirmware = data
                askScreen = true
            }
            .confirmationDialog("Which screen is this firmware for?", isPresented: $askScreen, titleVisibility: .visible) {
                Button("Indoor screen" + ((board.sys.variant ?? 0) == 0 ? " (this board now)" : "")) { install(0) }
                Button("Outdoor screen" + ((board.sys.variant ?? 0) == 1 ? " (this board now)" : "")) { install(1) }
                Button("Cancel", role: .cancel) { pendingFirmware = nil }
            } message: {
                Text("The board uses this to pick its panel settings after the update.")
            }
        }
        .presentationDetents([.medium, .large])
    }
}

extension SettingsSheet {
    fileprivate func install(_ screen: Int) {
        guard let data = pendingFirmware else { return }
        pendingFirmware = nil
        dismiss()                                   // the progress sheet opens on the main screen
        Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(450))
            board.installFirmware(data, variant: screen)
        }
    }
}

extension BoardInfo {
    var wifiText: String {
        switch w {
        case "online":     return "Connected to \(ssid ?? "Wi-Fi")"
        case "connecting": return "Connecting to \(ssid ?? "Wi-Fi")…"
        case "setup":      return "Setup hotspot \(ap ?? "on")"
        case "off":        return "Not set up"
        default:           return "—"
        }
    }
}

// MARK: - Wi-Fi setup ---------------------------------------------------------------

struct WifiSetupView: View {
    @ObservedObject var board: Board
    @State private var chosen = ""
    @State private var otherName = ""
    @State private var password = ""
    @State private var askPassword = false

    var body: some View {
        List {
            Section {
                if board.networks.isEmpty {
                    HStack(spacing: 10) { ProgressView(); Text("Scanning…").foregroundStyle(.secondary) }
                }
                ForEach(board.networks) { n in
                    Button {
                        chosen = n.s; password = ""
                        if n.l == 1 { askPassword = true } else { board.joinWifi(n.s, password: "") }
                    } label: {
                        HStack {
                            Text(n.s)
                            Spacer()
                            if n.l == 1 { Image(systemName: "lock.fill").font(.caption).foregroundStyle(.secondary) }
                            SignalBars(rssi: n.r)
                        }
                    }
                    .foregroundStyle(.primary)
                }
            } header: {
                Text("Networks the board can see")
            } footer: {
                Text("Pull down to scan again. 5 GHz-only networks won't appear.")
            }
            Section("Other network") {
                TextField("Network name", text: $otherName)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                Button("Join…") { chosen = otherName; password = ""; askPassword = true }
                    .disabled(otherName.isEmpty)
            }
            Section("Board") {
                LabeledContent("Status", value: board.sys.wifiText)
                if let ip = board.sys.ip, !ip.isEmpty { LabeledContent("Address", value: ip) }
            }
        }
        .navigationTitle("Wi-Fi")
        .onAppear { board.scanWifi() }
        .refreshable { board.scanWifi() }
        .alert("Password for \(chosen)", isPresented: $askPassword) {
            SecureField("Password", text: $password)
            Button("Join") { board.joinWifi(chosen, password: password) }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("The board shows WIFI OK when it's connected.")
        }
    }
}

// MARK: - Live scores settings ------------------------------------------------------

struct LiveScoresView: View {
    @ObservedObject var board: Board
    @State private var enabled = Array(repeating: true, count: liveLeagues.count)
    @State private var favourites = ""          // the board's list: "NFL:ATL,MLB:ATL,DJOKOVIC"
    @State private var extraFavourites = ""     // the free-text part (no "LEAGUE:")
    @State private var idle = true

    private var favouriteTeamCount: Int { favourites.split(separator: ",").filter { $0.contains(":") }.count }

    var body: some View {
        Form {
            Section("Leagues") {
                ForEach(liveLeagues.indices, id: \.self) { i in
                    Toggle(liveLeagues[i].name, isOn: $enabled[i])
                }
            }
            Section {
                NavigationLink {
                    TeamPickerView(favourites: $favourites)
                } label: {
                    HStack {
                        Text("Favourite teams")
                        Spacer()
                        Text(favouriteTeamCount == 0 ? "All games" : "\(favouriteTeamCount)")
                            .foregroundStyle(.secondary)
                    }
                }
                TextField("Players or other teams: DJOKOVIC, UGA", text: $extraFavourites)
                    .textInputAutocapitalization(.characters)
                    .autocorrectionDisabled()
            } header: {
                Text("Favourites")
            } footer: {
                Text("Pick teams, and type player surnames or college abbreviations. Leave both empty to show every game.")
            }
            Section {
                Toggle("Show when the board is idle", isOn: $idle)
            } footer: {
                Text("After 2 minutes on the main menu, the board shows live scores. Any button or a new score brings it back.")
            }
            Section {
                Button("Save") { save() }
                Button("Save and show live scores now") { save(); board.send("live", ["on": true]) }
            }
        }
        .navigationTitle("Live scores")
        .onAppear {
            let mask = board.sys.lg ?? allLeaguesMask
            enabled = liveLeagues.map { mask & (1 << $0.bit) != 0 }
            let all = (board.sys.fav ?? "").split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }
            favourites = all.filter { $0.contains(":") }.joined(separator: ",")
            extraFavourites = all.filter { !$0.contains(":") && !$0.isEmpty }.joined(separator: ", ")
            idle = board.sys.idle ?? true
        }
    }

    private func save() {
        var mask = 0
        for i in enabled.indices where enabled[i] { mask |= 1 << liveLeagues[i].bit }
        let extra = extraFavourites.uppercased().split(separator: ",")
            .map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
        let list = (favourites.split(separator: ",").map(String.init) + extra).joined(separator: ",")
        board.setLive(leagues: mask, favourites: String(list.prefix(159)), idle: idle)
    }
}

// MARK: - Team badges and the favourites picker ------------------------------------------

/// A team's logo if the private build's asset catalog has it, otherwise its initials
/// on the team colours (the public build).
struct TeamBadge: View {
    let team: TeamInfo
    var size: CGFloat = 40

    private func colour(_ c: UInt32) -> Color {
        Color(red: Double((c >> 16) & 255) / 255, green: Double((c >> 8) & 255) / 255, blue: Double(c & 255) / 255)
    }
    private func luma(_ c: UInt32) -> Int { (299 * Int((c >> 16) & 255) + 587 * Int((c >> 8) & 255) + 114 * Int(c & 255)) / 1000 }

    var body: some View {
        if let logo = UIImage(named: team.logoName) {
            Image(uiImage: logo).resizable().interpolation(.high).scaledToFit()
                .frame(width: size, height: size)
        } else {
            let fg: UInt32 = abs(luma(team.primary) - luma(team.secondary)) < 110
                ? (luma(team.primary) > 140 ? 0x000000 : 0xFFFFFF) : team.secondary
            RoundedRectangle(cornerRadius: size * 0.18)
                .fill(colour(team.primary))
                .overlay(RoundedRectangle(cornerRadius: size * 0.18).stroke(.secondary.opacity(0.3)))
                .overlay(
                    Text(team.abbr).font(.system(size: size * 0.34, weight: .heavy, design: .rounded))
                        .minimumScaleFactor(0.5).lineLimit(1).padding(3)
                        .foregroundStyle(colour(fg))
                )
                .frame(width: size, height: size)
        }
    }
}

struct TeamPickerView: View {
    @Binding var favourites: String            // "NFL:ATL,MLB:ATL"
    @State private var league = teamLeagues[0].key
    @State private var search = ""

    private var chosen: Set<String> { Set(favourites.split(separator: ",").map(String.init)) }
    private var teams: [TeamInfo] {
        let q = search.trimmingCharacters(in: .whitespaces).lowercased()
        return allTeams.filter {
            q.isEmpty ? $0.league == league
                      : $0.name.lowercased().contains(q) || $0.abbr.lowercased() == q
        }
    }

    var body: some View {
        ScrollView {
            if search.isEmpty {
                Picker("League", selection: $league) {
                    ForEach(teamLeagues, id: \.key) { Text($0.name).tag($0.key) }
                }
                .pickerStyle(.menu)
                .padding(.top, 4)
            }
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 76), spacing: 10)], spacing: 14) {
                ForEach(teams) { t in
                    let on = chosen.contains(t.id)
                    Button { toggle(t) } label: {
                        VStack(spacing: 4) {
                            TeamBadge(team: t, size: 48)
                                .overlay(alignment: .topTrailing) {
                                    if on {
                                        Image(systemName: "star.circle.fill").foregroundStyle(.yellow, .black)
                                            .offset(x: 6, y: -6)
                                    }
                                }
                            Text(t.name).font(.caption2).lineLimit(2).multilineTextAlignment(.center)
                                .foregroundStyle(on ? .primary : .secondary)
                        }
                        .padding(6)
                        .background(on ? Color.yellow.opacity(0.15) : .clear, in: RoundedRectangle(cornerRadius: 10))
                    }
                    .buttonStyle(.plain)
                }
            }
            .padding(.horizontal)
        }
        .searchable(text: $search, prompt: "Search all teams")
        .navigationTitle("Favourite teams")
        .toolbar {
            if !favourites.isEmpty { Button("Clear") { favourites = "" } }
        }
    }

    private func toggle(_ t: TeamInfo) {
        var list = favourites.split(separator: ",").map(String.init)
        if let i = list.firstIndex(of: t.id) { list.remove(at: i) } else { list.append(t.id) }
        favourites = list.joined(separator: ",")
    }
}

// MARK: - Firmware update progress ---------------------------------------------------

struct UpdateSheet: View {
    @ObservedObject var board: Board
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(spacing: 18) {
            Text("Firmware update").font(.headline)
            switch board.update {
            case .starting:
                ProgressView()
                Text("Starting…")
            case .sending(let f):
                ProgressView(value: f)
                Text("\(Int(f * 100))%").font(.title2.monospacedDigit().bold())
                Text("Keep the app open and the phone near the board.")
                    .font(.footnote).foregroundStyle(.secondary).multilineTextAlignment(.center)
            case .finishing:
                ProgressView()
                Text("Checking the firmware…")
            case .done:
                Image(systemName: "checkmark.circle.fill").font(.largeTitle).foregroundStyle(.green)
                Text("Updated. The board is restarting and will reconnect by itself.").multilineTextAlignment(.center)
            case .failed(let message):
                Image(systemName: "xmark.octagon.fill").font(.largeTitle).foregroundStyle(.red)
                Text(message).multilineTextAlignment(.center)
            case .idle:
                EmptyView()
            }
            if board.update.active {
                Button("Cancel update", role: .destructive) { board.cancelFirmware() }
            } else {
                Button("Close") { dismiss() }.buttonStyle(.borderedProminent)
            }
        }
        .padding(24)
        .presentationDetents([.medium])
        .interactiveDismissDisabled(board.update.active)
    }
}

struct NamesSheet: View {
    @ObservedObject var board: Board
    let sport: Sport
    @Environment(\.dismiss) private var dismiss
    @State private var a = ""
    @State private var b = ""

    var body: some View {
        let labels = sport.sideLabels
        NavigationStack {
            Form {
                Section {
                    TextField(labels.0, text: $a).textInputAutocapitalization(.characters)
                    TextField(labels.1, text: $b).textInputAutocapitalization(.characters)
                } footer: {
                    Text("Up to \(sport.nameLength) letters. Long names scroll slowly on the board. For spoken names, add clips with make_voice_clips.py (--name / --team).")
                }
            }
            .navigationTitle("\(sport.title) names")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        board.send("names", ["game": sport.rawValue, "a": a, "b": b])
                        dismiss()
                    }
                    .disabled(a.isEmpty && b.isEmpty)
                }
            }
            .onAppear {
                if board.state.sport == sport { a = board.state.name(0); b = board.state.name(1) }
            }
            .onChange(of: a) { _, v in a = clean(v) }
            .onChange(of: b) { _, v in b = clean(v) }
        }
        .presentationDetents([.medium])
    }

    private func clean(_ v: String) -> String {
        String(v.uppercased().filter { $0.isLetter || $0.isNumber }.prefix(sport.nameLength))
    }
}

// MARK: - Board picker ---------------------------------------------------------------

struct BoardPickerSheet: View {
    @ObservedObject var board: Board
    @Environment(\.dismiss) private var dismiss
    private let tick = Timer.publish(every: 2, on: .main, in: .common).autoconnect()

    var body: some View {
        NavigationStack {
            List {
                Section {
                    if board.found.isEmpty {
                        HStack(spacing: 12) {
                            ProgressView()
                            Text("Looking for scoreboards…").foregroundStyle(.secondary)
                        }
                    }
                    ForEach(board.found) { b in
                        Button { board.choose(b) } label: {
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(b.name).font(.headline)
                                    if b.id == board.chosenID {
                                        Text(board.link == .connected ? "Connected" : "Chosen")
                                            .font(.caption).foregroundStyle(.green)
                                    }
                                }
                                Spacer()
                                SignalBars(rssi: b.rssi)
                            }
                        }
                        .foregroundStyle(.primary)
                    }
                } header: {
                    Text("Nearby scoreboards")
                } footer: {
                    Text("Stand near the board you want: it is usually the strongest signal. A board already in use by another phone is hidden until that phone disconnects. You can rename boards (e.g. Court 1, Court 2) in Settings.")
                }
            }
            .navigationTitle("Choose scoreboard")
            .toolbar {
                if board.chosenID != nil {
                    ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                }
            }
            .onReceive(tick) { _ in board.pruneStale() }
            .onAppear { board.pickerAppeared() }
            .onDisappear { board.pickerClosed() }
        }
        .interactiveDismissDisabled(board.chosenID == nil)
    }
}

struct SignalBars: View {
    let rssi: Int
    private var level: Int { rssi > -60 ? 4 : rssi > -70 ? 3 : rssi > -80 ? 2 : 1 }
    var body: some View {
        HStack(alignment: .bottom, spacing: 2) {
            ForEach(1...4, id: \.self) { i in
                RoundedRectangle(cornerRadius: 1)
                    .fill(i <= level ? Color.green : Color.gray.opacity(0.3))
                    .frame(width: 4, height: CGFloat(4 + i * 4))
            }
        }
        .accessibilityLabel("Signal \(level) of 4")
    }
}
