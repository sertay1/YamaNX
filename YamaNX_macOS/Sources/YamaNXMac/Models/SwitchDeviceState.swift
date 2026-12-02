import Foundation

public enum SwitchConnectionMode: Equatable {
    case dbiMTP(deviceName: String)
    case sdVolume(volumeName: String, volumeURL: URL)
    
    public var badgeTitle: String {
        switch self {
        case .dbiMTP(let name):
            return "DBI USB Bağlı (\(name))"
        case .sdVolume(let name, _):
            return "SD Kart Bağlı (\(name))"
        }
    }
}

public struct InstalledSwitchGame: Equatable, Hashable {
    public let titleId: String           // Uppercase 16-hex base Title ID
    public var titleName: String
    public var baseVersion: String?      // e.g. "1.0.0"
    public var updateVersion: String?    // e.g. "1.0.4" (if update installed)
    public var rawVersionNumber: Int?
    public var dlcCount: Int
    public var storageLocation: String   // "SD" / "NAND" / ""
    
    /// Effective active game version on Switch: update version takes precedence over base version.
    public var activeDisplayVersion: String? {
        if let upd = updateVersion, !upd.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return upd
        }
        if let base = baseVersion, !base.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return base
        }
        return nil
    }
}

public enum GameInstallDestination: String, CaseIterable, Identifiable, Sendable {
    case sdCard = "SD Kart (MicroSD Install)"
    case nand = "Dahili Hafıza (NAND Install)"
    
    public var id: String { rawValue }
}

public struct SwitchInventorySnapshot: Equatable {
    public let mode: SwitchConnectionMode
    public let sdFreeBytes: UInt64
    public let sdTotalBytes: UInt64
    public let nandFreeBytes: UInt64
    public let supportsSDGameInstall: Bool
    public let supportsNANDGameInstall: Bool
    /// Keyed by uppercase 16-hex base Title ID (from `4: Installed games` in Full RAM mode)
    public let installedGames: [String: InstalledSwitchGame]
    /// Fallback game names from `7: Saves/Installed games` when DBI is launched in Applet Mode
    public let installedGameNamesFallback: [String]
    /// Keyed by uppercase 16-hex Title ID -> install state on SD:/atmosphere/contents/
    public let installedPatches: [String: PatchInstallState]
    /// Warning if DBI `Installed games` virtual storage was disabled in `dbi.config`
    public let warnings: [String]
    
    public var formattedFreeSpace: String {
        ByteCountFormatter.string(fromByteCount: Int64(sdFreeBytes), countStyle: .file)
    }
    
    public var formattedNANDFreeSpace: String {
        ByteCountFormatter.string(fromByteCount: Int64(nandFreeBytes), countStyle: .file)
    }
}
