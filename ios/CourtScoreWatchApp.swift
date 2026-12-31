// =============================================================================
//  CourtScoreWatchApp.swift — Apple Watch remote for the CourtScore scoreboard
//
//  The Watch doesn't use Bluetooth itself. Every tap goes to the CourtScore app on
//  the iPhone (WatchConnectivity), which sends it to the board. The board's score
//  comes back the same way, so the Watch always shows what the board shows.
//
//  Xcode setup
//    1. Watch target only: in this file's Target Membership, tick
//       "CourtScore Watch App" and untick "CourtScore".
//    2. Delete the two files Xcode generated in the Watch App folder
//       (ContentView.swift and the ...App.swift file); this file replaces both.
//    3. The iPhone app must be the updated CourtScoreApp.swift (it has the relay).
//
//  Keeping the score on screen (Watch target > Signing & Capabilities)
//    - + Capability > HealthKit
//    - + Capability > Background Modes > tick "Workout processing"
//    - Info: "Privacy - Health Share Usage Description" and
//      "Privacy - Health Update Usage Description" = "Keeps the score on screen and
//      saves your match as a workout". Add the same two lines to the iPhone target too.
//    While a match is on, the app runs as a workout (tennis, pickleball, softball or
//    soccer), which keeps it on screen with your wrist down. It ends from the Game menu
//    and is saved to the Health and Fitness apps.
//
//  On court
//    - Open CourtScore on the iPhone once so it connects to the board, then use the
//      Watch. The phone can stay locked in your bag.
//    - Watch app > settings for CourtScore: set "Return to Clock" to "After 1 hour"
//      so the Watch stays on the score between points.
// =============================================================================
import SwiftUI
import WatchKit
@preconcurrency import HealthKit
import Combine
@preconcurrency import WatchConnectivity

// MARK: - Board state (same JSON the board sends) ----------------------------------

struct BoardState: Decodable, Equatable {
    var scr: String?
    var game: String?
    var n: [String]?
    var bn: String?
    // tennis
    var sets: [[Int]]?
    var pts: [String]?
    var srv: Int?
    var tb: Bool?
    var done: Bool?
    // softball
    var inn: [[Int]]?
    var i: Int?
    var h: String?
    var b: Int?
    var s: Int?
    var o: Int?
    var fin: Bool?
    // soccer
    var sc: [Int]?
    var half: Int?
    var len: Int?
    var add: Int?
    var secs: Int?
    var run: Bool?
    var end: Bool?
    // pickleball
    var ps: [Int]?
    var pg: [Int]?
    var pv: Int?
    var pn: Int?
    var call: String?
    var to: Int?
    var bo: Int?
    var dbl: Bool?
    var rly: Bool?

    func name(_ i: Int) -> String { n?[safe: i] ?? (i == 0 ? "HOME" : "AWAY") }
}

extension Array {
    subscript(safe i: Int) -> Element? { indices.contains(i) ? self[i] : nil }
}

// MARK: - Link to the iPhone -----------------------------------------------------

@MainActor
final class WatchModel: NSObject, ObservableObject, WCSessionDelegate {
    @Published private(set) var state = BoardState()
    @Published private(set) var stateTime = Date()
    @Published private(set) var link = "unknown"       // the iPhone's link to the board
    @Published private(set) var boardName = ""
    @Published private(set) var phoneReachable = false
    @Published private(set) var lastUpdate: Date?      // when a score last arrived (shown in the Game menu)

    override init() {
        super.init()
        if WCSession.isSupported() {
            WCSession.default.delegate = self
            WCSession.default.activate()
        }
    }

    var ready: Bool { phoneReachable && link == "connected" }

    /// Send one command, e.g. send("point", ["p": 0]). Clicks on success, buzzes on failure.
    func send(_ cmd: String, _ extra: [String: Any] = [:]) {
        var msg = extra
        msg["cmd"] = cmd
        let session = WCSession.default
        guard session.activationState == .activated, session.isReachable else { failed(); return }
        session.sendMessage(msg, replyHandler: nil) { _ in
            Task { @MainActor in self.failed() }            // phone didn't get it
        }
        WKInterfaceDevice.current().play(.click)
    }

    /// Ask the iPhone for the current score (on launch, on wrist raise, when the phone comes back).
    func sync() {
        let session = WCSession.default
        guard session.activationState == .activated, session.isReachable else { return }
        session.sendMessage(["cmd": "sync"], replyHandler: nil, errorHandler: nil)
    }

    private func failed() { WKInterfaceDevice.current().play(.failure) }

    private func apply(_ data: Data?, _ t: Double?, _ link: String?, _ name: String?) {
        if let data, let s = try? JSONDecoder().decode(BoardState.self, from: data) {
            state = s
            lastUpdate = Date()
        }
        if let t { stateTime = Date(timeIntervalSince1970: t) }
        if let link { self.link = link }
        if let name { boardName = name }
    }

    // WatchConnectivity calls these on a background queue: copy out the values, then hop to main.
    nonisolated func session(_ s: WCSession, activationDidCompleteWith st: WCSessionActivationState, error: Error?) {
        let c = s.receivedApplicationContext
        let d = c["state"] as? Data, t = c["t"] as? Double, l = c["link"] as? String, n = c["name"] as? String
        let r = s.isReachable
        Task { @MainActor in self.apply(d, t, l, n); self.phoneReachable = r; self.sync() }
    }
    nonisolated func session(_ s: WCSession, didReceiveApplicationContext c: [String: Any]) {
        let d = c["state"] as? Data, t = c["t"] as? Double, l = c["link"] as? String, n = c["name"] as? String
        Task { @MainActor in self.apply(d, t, l, n) }
    }
    nonisolated func session(_ s: WCSession, didReceiveMessage c: [String: Any]) {
        let d = c["state"] as? Data, t = c["t"] as? Double, l = c["link"] as? String, n = c["name"] as? String
        Task { @MainActor in self.apply(d, t, l, n) }
    }
    nonisolated func sessionReachabilityDidChange(_ s: WCSession) {
        let r = s.isReachable
        Task { @MainActor in
            self.phoneReachable = r
            if r { self.sync() }
        }
    }
}

// MARK: - Keep the score on screen (workout session) --------------------------------

/// A running workout keeps the app in front with the wrist down (Always On shows a dimmed
/// score) and means raising the wrist goes straight back to the buttons, with no tap.
@MainActor
final class WorkoutKeeper: NSObject, ObservableObject, HKWorkoutSessionDelegate {
    @Published private(set) var running = false
    private let store = HKHealthStore()
    private var session: HKWorkoutSession?
    private var builder: HKLiveWorkoutBuilder?

    static func activity(_ game: String?) -> HKWorkoutActivityType {
        switch game {
        case "pickleball": return .pickleball
        case "softball":   return .softball
        case "soccer":     return .soccer
        default:           return .tennis
        }
    }

    func start(for game: String?) {
        guard !running, HKHealthStore.isHealthDataAvailable() else { return }
        let share: Set<HKSampleType> = [HKObjectType.workoutType()]
        let read: Set<HKObjectType> = [HKQuantityType(.heartRate), HKQuantityType(.activeEnergyBurned)]
        store.requestAuthorization(toShare: share, read: read) { ok, _ in
            Task { @MainActor in if ok { self.begin(game) } }
        }
    }

    private func begin(_ game: String?) {
        guard !running else { return }
        let config = HKWorkoutConfiguration()
        config.activityType = Self.activity(game)
        config.locationType = .outdoor
        guard let s = try? HKWorkoutSession(healthStore: store, configuration: config) else { return }
        let b = s.associatedWorkoutBuilder()
        b.dataSource = HKLiveWorkoutDataSource(healthStore: store, workoutConfiguration: config)
        s.delegate = self
        session = s; builder = b
        let now = Date()
        s.startActivity(with: now)
        b.beginCollection(withStart: now) { _, _ in }
        running = true
    }

    /// Ends the workout and saves it to Health (or throws it away).
    func end(save: Bool = true) {
        guard let s = session, let b = builder else { running = false; return }
        session = nil; builder = nil; running = false
        s.end()
        b.endCollection(withEnd: Date()) { _, _ in
            if save { b.finishWorkout { _, _ in } } else { b.discardWorkout() }
        }
    }

    nonisolated func workoutSession(_ s: HKWorkoutSession, didChangeTo to: HKWorkoutSessionState,
                                    from: HKWorkoutSessionState, date: Date) {
        if to == .ended || to == .stopped {
            Task { @MainActor in if self.session == nil || self.session === s { self.running = false } }
        }
    }
    nonisolated func workoutSession(_ s: HKWorkoutSession, didFailWithError error: Error) {
        Task { @MainActor in self.running = false; self.session = nil; self.builder = nil }
    }
}

// MARK: - App ----------------------------------------------------------------------

@main
struct CourtScoreWatchApp: App {
    @StateObject private var model = WatchModel()
    @StateObject private var workout = WorkoutKeeper()
    var body: some Scene {
        WindowGroup {
            WatchRoot().environmentObject(model).environmentObject(workout)
        }
    }
}

struct WatchRoot: View {
    @EnvironmentObject var m: WatchModel
    @EnvironmentObject var workout: WorkoutKeeper
    @Environment(\.scenePhase) private var phase
    @Environment(\.isLuminanceReduced) private var dimmed     // wrist down, Always On
    @AppStorage("keepOn") private var keepOn = true

    var body: some View {
        NavigationStack {
            Group {
                if m.lastUpdate == nil && !m.ready {
                    StatusView()                                    // nothing to show yet
                } else if dimmed {
                    AlwaysOnScore()                                 // big, simple, no buttons
                } else {
                    VStack(spacing: 2) {
                        switch m.state.game {
                        case "softball":   SoftballWatch()
                        case "soccer":     SoccerWatch()
                        case "pickleball": PickleballWatch()
                        default:           TennisWatch()
                        }
                        // Keep the last score up and just flag the link, instead of hiding everything.
                        if !m.ready {
                            Text(m.phoneReachable ? "Board not connected" : "Reconnecting to iPhone…")
                                .font(.caption2).foregroundStyle(.orange)
                        }
                    }
                }
            }
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    NavigationLink { GamePicker() } label: { Image(systemName: "list.bullet") }
                }
            }
        }
        .onAppear { m.sync(); startWorkoutIfWanted() }
        .onChange(of: phase) { _, p in if p == .active { m.sync() } }   // wrist raised
        .onChange(of: m.lastUpdate) { _, _ in startWorkoutIfWanted() }
    }

    private func startWorkoutIfWanted() {
        if keepOn && !workout.running && m.lastUpdate != nil { workout.start(for: m.state.game) }
    }
}

/// What shows with the wrist down: the score only, readable at a glance.
struct AlwaysOnScore: View {
    @EnvironmentObject var m: WatchModel

    var body: some View {
        let s = m.state
        VStack(spacing: 6) {
            switch s.game {
            case "pickleball":
                row(s.name(0), "\(s.ps?[safe: 0] ?? 0)", serving: s.pv == 0)
                row(s.name(1), "\(s.ps?[safe: 1] ?? 0)", serving: s.pv == 1)
                Text(s.done == true ? "Match over" : (s.call ?? "")).font(.caption)
            case "softball":
                let runs = (s.inn ?? [[], []]).map { $0.reduce(0, +) }
                row(s.name(0), "\(runs[safe: 0] ?? 0)", serving: s.h != "bot")
                row(s.name(1), "\(runs[safe: 1] ?? 0)", serving: s.h == "bot")
                Text(s.fin == true ? "Final" : "\(s.h == "bot" ? "▼" : "▲")\(s.i ?? 1)  B\(s.b ?? 0) S\(s.s ?? 0) O\(s.o ?? 0)")
                    .font(.caption.monospacedDigit())
            case "soccer":
                row(s.name(0), "\(s.sc?[safe: 0] ?? 0)", serving: false)
                row(s.name(1), "\(s.sc?[safe: 1] ?? 0)", serving: false)
                Text(s.end == true ? ((s.half ?? 1) == 1 ? "Half time" : "Full time") : ((s.half ?? 1) == 1 ? "1st half" : "2nd half"))
                    .font(.caption)
            default:
                let set = s.sets?.last ?? [0, 0]
                row(s.name(0), s.done == true ? "\(set[safe: 0] ?? 0)" : "\(set[safe: 0] ?? 0)  \(s.pts?[safe: 0] ?? "0")", serving: s.srv == 1)
                row(s.name(1), s.done == true ? "\(set[safe: 1] ?? 0)" : "\(set[safe: 1] ?? 0)  \(s.pts?[safe: 1] ?? "0")", serving: s.srv == 2)
            }
        }
        .padding(.horizontal, 4)
    }

    private func row(_ name: String, _ score: String, serving: Bool) -> some View {
        HStack {
            Circle().fill(.yellow).frame(width: 6, height: 6).opacity(serving ? 1 : 0)
            Text(name).font(.title3).lineLimit(1).minimumScaleFactor(0.5)   // names are up to 12 letters
            Spacer()
            Text(score).font(.title2.monospacedDigit().bold())
        }
    }
}

/// Shown until the iPhone is reachable and connected to the board.
struct StatusView: View {
    @EnvironmentObject var m: WatchModel
    var body: some View {
        VStack(spacing: 8) {
            Image(systemName: m.phoneReachable ? "antenna.radiowaves.left.and.right" : "iphone.slash")
                .font(.title2)
                .foregroundStyle(.orange)
            Text(message).font(.footnote).multilineTextAlignment(.center)
        }
        .padding()
    }
    private var message: String {
        if !m.phoneReachable { return "Open CourtScore on your iPhone" }
        switch m.link {
        case "off":        return "Turn on Bluetooth on your iPhone"
        case "scanning":   return "iPhone is looking for the scoreboard"
        case "connecting": return "iPhone is connecting to \(m.boardName.isEmpty ? "the scoreboard" : m.boardName)"
        default:           return "Waiting for the scoreboard"
        }
    }
}

struct GamePicker: View {
    @EnvironmentObject var m: WatchModel
    @EnvironmentObject var workout: WorkoutKeeper
    @Environment(\.dismiss) private var dismiss
    @AppStorage("keepOn") private var keepOn = true
    var body: some View {
        List {
            ForEach([("tennis", "Tennis"), ("pickleball", "Pickleball"), ("softball", "Softball"), ("soccer", "Soccer")], id: \.0) { key, title in
                Button {
                    m.send("game", ["name": key])
                    dismiss()
                } label: {
                    HStack {
                        Text(title)
                        Spacer()
                        if m.state.game == key { Image(systemName: "checkmark").foregroundStyle(.green) }
                    }
                }
            }
            Button("Undo last") { m.send("undo"); dismiss() }
            Section {
                Toggle("Keep score on screen", isOn: $keepOn)
                    .onChange(of: keepOn) { _, on in
                        if on { workout.start(for: m.state.game) } else { workout.end() }
                    }
                if workout.running {
                    Button("End workout") { workout.end(); keepOn = false }
                }
            } footer: {
                Text("Runs as a workout so the score stays up with your wrist down. Saved to Fitness when you end it.")
            }
            Section {
                if let t = m.lastUpdate {
                    Text("Score updated \(t.formatted(date: .omitted, time: .standard))")
                } else {
                    Text("No score received yet")
                }
                Text("Board: \(m.boardName.isEmpty ? "-" : m.boardName)")
            }
            .font(.footnote)
            .foregroundStyle(.secondary)
        }
        .navigationTitle("Game")
    }
}

// MARK: - Tennis -------------------------------------------------------------------

struct TennisWatch: View {
    @EnvironmentObject var m: WatchModel

    var body: some View {
        let s = m.state
        let current = s.sets?.last ?? [0, 0]
        VStack(spacing: 6) {
            ForEach(0..<2, id: \.self) { p in
                Button { m.send("point", ["p": p]) } label: {
                    HStack(spacing: 6) {
                        Circle().fill(.yellow).frame(width: 6, height: 6)
                            .opacity(s.done != true && (s.srv ?? 1) == p + 1 ? 1 : 0)
                        Text(s.name(p)).font(.headline).lineLimit(1).minimumScaleFactor(0.5)
                        Spacer()
                        Text("\(current[safe: p] ?? 0)").foregroundStyle(.green)
                        Text(s.done == true ? "" : (s.pts?[safe: p] ?? "0"))
                            .font(.title3.bold())
                            .foregroundStyle(.orange)
                            .frame(minWidth: 30, alignment: .trailing)
                    }
                    .frame(maxWidth: .infinity, minHeight: 50)
                }
                .tint(p == 0 ? .green : .blue)
            }
            HStack {
                if s.tb == true { Text("Tiebreak").foregroundStyle(.yellow) }
                if s.done == true { Text("Match over").foregroundStyle(.yellow) }
                Spacer()
                Button { m.send("undo") } label: { Image(systemName: "arrow.uturn.backward") }
                    .buttonStyle(.plain)
            }
            .font(.footnote)
        }
        .navigationTitle("Tennis")
    }
}

// MARK: - Pickleball ---------------------------------------------------------------

struct PickleballWatch: View {
    @EnvironmentObject var m: WatchModel

    var body: some View {
        let s = m.state
        let points = s.ps ?? [0, 0]
        let serving = s.pv ?? 0
        VStack(spacing: 6) {
            ForEach(0..<2, id: \.self) { p in
                Button { m.send("rally", ["p": p]) } label: {
                    HStack(spacing: 6) {
                        Circle().fill(.yellow).frame(width: 6, height: 6)
                            .opacity(s.done != true && serving == p ? 1 : 0)
                        Text(s.name(p)).font(.headline).lineLimit(1).minimumScaleFactor(0.5)
                        if s.done != true && serving == p && s.dbl == true && s.rly != true {
                            Text("S\(s.pn ?? 1)").font(.caption2.bold()).foregroundStyle(.yellow)
                        }
                        Spacer()
                        if (s.bo ?? 1) > 1 { Text("\(s.pg?[safe: p] ?? 0)").foregroundStyle(.blue) }
                        Text(s.done == true ? "" : "\(points[safe: p] ?? 0)")
                            .font(.title3.bold())
                            .foregroundStyle(.orange)
                            .frame(minWidth: 26, alignment: .trailing)
                    }
                    .frame(maxWidth: .infinity, minHeight: 50)
                }
                .tint(p == 0 ? .green : .blue)
            }
            HStack {
                Text(s.done == true ? "Match over" : (s.call ?? "0-0-2")).foregroundStyle(.yellow)
                Spacer()
                Button { m.send("undo") } label: { Image(systemName: "arrow.uturn.backward") }
                    .buttonStyle(.plain)
            }
            .font(.footnote)
        }
        .navigationTitle("Pickleball")
    }
}

// MARK: - Softball -----------------------------------------------------------------

struct SoftballWatch: View {
    @EnvironmentObject var m: WatchModel

    var body: some View {
        let s = m.state
        let runs = (s.inn ?? [[], []]).map { $0.reduce(0, +) }
        ScrollView {
            VStack(spacing: 6) {
                HStack {
                    Text(s.fin == true ? "FINAL" : "\(s.h == "bot" ? "▼" : "▲")\(s.i ?? 1)")
                        .foregroundStyle(.yellow)
                    Spacer()
                    Text("\(s.name(0)) \(runs[safe: 0] ?? 0)").lineLimit(1).minimumScaleFactor(0.5)
                    Text("\(s.name(1)) \(runs[safe: 1] ?? 0)").lineLimit(1).minimumScaleFactor(0.5)
                }
                .font(.system(.footnote, design: .monospaced).bold())

                HStack(spacing: 8) {
                    Lights(label: "B", count: s.b ?? 0, max: 3, color: .green)
                    Lights(label: "S", count: s.s ?? 0, max: 2, color: .red)
                    Lights(label: "O", count: s.o ?? 0, max: 2, color: .red)
                }

                LazyVGrid(columns: [GridItem(.flexible()), GridItem(.flexible())], spacing: 6) {
                    Button("Ball")   { m.send("ball") }.tint(.green)
                    Button("Strike") { m.send("strike") }.tint(.red)
                    Button("Foul")   { m.send("foul") }.tint(.orange)
                    Button("Out")    { m.send("out") }.tint(.gray)
                    Button("Hit")    { m.send("hit") }.tint(.teal)
                    Button("Run")    { m.send("run") }.tint(.blue)
                }
                Button { m.send("undo") } label: { Label("Undo", systemImage: "arrow.uturn.backward") }
                    .font(.footnote)
            }
        }
        .navigationTitle("Softball")
    }
}

struct Lights: View {
    let label: String
    let count: Int
    let max: Int
    let color: Color
    var body: some View {
        HStack(spacing: 2) {
            Text(label).font(.caption2.bold())
            ForEach(0..<max, id: \.self) { i in
                Circle().fill(i < count ? color : color.opacity(0.25)).frame(width: 8, height: 8)
            }
        }
    }
}

// MARK: - Soccer -------------------------------------------------------------------

struct SoccerWatch: View {
    @EnvironmentObject var m: WatchModel

    var body: some View {
        let s = m.state
        let score = s.sc ?? [0, 0]
        let running = s.run ?? false
        let ended = s.end ?? false
        ScrollView {
            VStack(spacing: 6) {
                HStack {
                    VStack { Text(s.name(0)).font(.caption2).lineLimit(1).minimumScaleFactor(0.5); Text("\(score[safe: 0] ?? 0)").font(.title2.bold()).foregroundStyle(.red) }
                    Spacer()
                    WatchClock(state: s, stateTime: m.stateTime)
                    Spacer()
                    VStack { Text(s.name(1)).font(.caption2).lineLimit(1).minimumScaleFactor(0.5); Text("\(score[safe: 1] ?? 0)").font(.title2.bold()).foregroundStyle(.red) }
                }
                Text(ended ? ((s.half ?? 1) == 1 ? "Half time" : "Full time") : ((s.half ?? 1) == 1 ? "1st half" : "2nd half"))
                    .font(.caption2)
                    .foregroundStyle(ended ? .red : .secondary)

                HStack(spacing: 6) {
                    Button { m.send("goal", ["team": 0]) } label: { Text("Goal \(s.name(0))").lineLimit(1).minimumScaleFactor(0.5) }.tint(.green)
                    Button { m.send("goal", ["team": 1]) } label: { Text("Goal \(s.name(1))").lineLimit(1).minimumScaleFactor(0.5) }.tint(.blue)
                }
                .font(.footnote)

                if ended && (s.half ?? 1) == 1 {
                    Button("Start 2nd half") { m.send("nexthalf") }.tint(.indigo)
                } else {
                    Button(running ? "Pause clock" : "Start clock") {
                        m.send("clock", ["act": running ? "pause" : "start"])
                    }
                    .tint(running ? .orange : .green)
                    .disabled(ended)
                }
                Button { m.send("undo") } label: { Label("Undo", systemImage: "arrow.uturn.backward") }
                    .font(.footnote)
            }
        }
        .navigationTitle("Soccer")
    }
}

/// Ticks locally between updates; the board stays the official clock.
struct WatchClock: View {
    let state: BoardState
    let stateTime: Date
    var body: some View {
        TimelineView(.periodic(from: .now, by: 1)) { ctx in
            let running = state.run ?? false
            let live = running ? Int(ctx.date.timeIntervalSince(stateTime)) : 0
            let secs = (state.secs ?? 0) + Swift.max(0, live)
            let regEnd = (state.half ?? 1) * (state.len ?? 45) * 60
            let color: Color = (state.end ?? false) ? .red : secs >= regEnd ? .orange : running ? .white : .yellow
            Text(String(format: "%02d:%02d", secs / 60, secs % 60))
                .font(.system(.body, design: .monospaced).bold())
                .foregroundStyle(color)
        }
    }
}
