import Foundation
import AppKit

public struct ConflictingUSBApp: Identifiable, Equatable {
    public var id: String { name }
    public let name: String
    public let pids: [Int32]
}

/// Detects and closes user-space macOS MTP/PTP apps (such as Google's Android File Transfer Agent,
/// OpenMTP, or ptpcamerad) that exclusively claim the Switch's USB MTP interface when DBI starts.
public enum USBConflictHelper {
    
    private static let knownProcessNames: [String] = [
        "Android File Transfer Agent",
        "Android File Transfer",
        "OpenMTP",
        "MacDroid"
    ]
    
    /// Lists currently running user processes known to hijack USB MTP interfaces.
    public static func detectConflictingApps() -> [ConflictingUSBApp] {
        var results: [ConflictingUSBApp] = []
        
        // Check NSWorkspace running applications first
        let runningApps = NSWorkspace.shared.runningApplications
        for target in knownProcessNames {
            let matchingPids = runningApps
                .filter { app in
                    guard let name = app.localizedName ?? app.executableURL?.lastPathComponent else { return false }
                    return name.caseInsensitiveCompare(target) == .orderedSame
                }
                .map { $0.processIdentifier }
            
            if !matchingPids.isEmpty {
                results.append(ConflictingUSBApp(name: target, pids: matchingPids))
                continue
            }
            
            // Fallback to pgrep -x for background helper agents not listed cleanly
            let pids = pgrepExact(processName: target)
            if !pids.isEmpty {
                results.append(ConflictingUSBApp(name: target, pids: pids))
            }
        }
        return results
    }
    
    /// Terminates conflicting user-owned MTP processes and optionally resets user `ptpcamerad`
    /// if it grabbed the PTP/MTP USB interface.
    @discardableResult
    public static func terminateConflictingApps(includePTPCameraDaemon: Bool = false) -> [String] {
        var closedNames: [String] = []
        let detected = detectConflictingApps()
        
        for conflict in detected {
            // Try graceful NSRunningApplication terminate first
            for app in NSWorkspace.shared.runningApplications where conflict.pids.contains(app.processIdentifier) {
                if !app.terminate() {
                    app.forceTerminate()
                }
            }
            // Ensure background agent processes are stopped
            runKillall(processName: conflict.name)
            closedNames.append(conflict.name)
        }
        
        if includePTPCameraDaemon {
            // Only terminates user-owned ptpcamerad instance if macOS spawned one for the MTP interface
            runKillall(processName: "ptpcamerad")
        }
        
        if !closedNames.isEmpty || includePTPCameraDaemon {
            // Give macOS IOKit USB stack 350ms to release the interface lock
            Thread.sleep(forTimeInterval: 0.35)
        }
        return closedNames
    }
    
    private static func pgrepExact(processName: String) -> [Int32] {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/pgrep")
        proc.arguments = ["-u", "\(getuid())", "-f", processName]
        let pipe = Pipe()
        proc.standardOutput = pipe
        proc.standardError = Pipe()
        do {
            try proc.run()
            proc.waitUntilExit()
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            guard let out = String(data: data, encoding: .utf8) else { return [] }
            let myPid = getpid()
            return out
                .split(whereSeparator: \.isNewline)
                .compactMap { Int32($0.trimmingCharacters(in: .whitespaces)) }
                .filter { $0 != myPid }
        } catch {
            return []
        }
    }
    
    private static func runKillall(processName: String) {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/killall")
        proc.arguments = [processName]
        proc.standardOutput = Pipe()
        proc.standardError = Pipe()
        try? proc.run()
        proc.waitUntilExit()
    }
}
