import Foundation

public enum VersionMatcher {
    
    /// Evaluates compatibility between a game's installed state on Switch and a patch's target version string.
    public static func evaluate(
        patchVersionRaw: String,
        installedGame: InstalledSwitchGame?,
        isDeviceConnected: Bool,
        hasInstalledGamesInventory: Bool
    ) -> VersionCompatibility {
        guard isDeviceConnected else {
            return .deviceDisconnected
        }
        // When connected in SD-card-only mode, DBI's `Installed games` inventory is empty
        guard hasInstalledGamesInventory else {
            let core = extractCoreVersion(from: patchVersionRaw)
            return .switchVersionUnknown(patchCoreVersion: core ?? "")
        }
        guard let game = installedGame else {
            return .gameNotInstalled
        }
        
        let corePatch = extractCoreVersion(from: patchVersionRaw)
        guard let switchVer = game.activeDisplayVersion, !switchVer.isEmpty else {
            return .switchVersionUnknown(patchCoreVersion: corePatch ?? "")
        }
        
        guard let patchVer = corePatch, !patchVer.isEmpty else {
            return .patchVersionUnspecified(switchVersion: cleanDisplay(switchVer))
        }
        
        if versionsMatch(switchVer: switchVer, patchVer: patchVer) {
            return .compatible(
                switchVersion: cleanDisplay(switchVer),
                patchCoreVersion: patchVer
            )
        } else {
            return .mismatch(
                switchVersion: cleanDisplay(switchVer),
                patchCoreVersion: patchVer
            )
        }
    }
    
    /// Extracts core version string from `yamalar.txt` strings such as:
    /// - `"V1.1.2 - The Wise Ones DLC"` -> `"1.1.2"`
    /// - `"V1.0.4 ve 2 DLCs"` -> `"1.0.4"`
    /// - `"V 1.3.0"` -> `"1.3.0"`
    /// - `"V1.1.0-00"` -> `"1.1.0-00"`
    /// - `""` -> `nil`
    public static func extractCoreVersion(from raw: String) -> String? {
        var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !s.isEmpty else { return nil }
        
        // Cut off Turkish/English DLC suffixes (" ve ", " and ", " +", " - ")
        let separators = [" ve ", " and ", " +", " - ", " – "]
        for sep in separators {
            if let range = s.range(of: sep, options: .caseInsensitive) {
                s = String(s[..<range.lowerBound])
            }
        }
        
        // Handle trailing "... DLC" without "ve"
        if let dlcRange = s.range(of: "dlc", options: .caseInsensitive) {
            let prefix = s[..<dlcRange.lowerBound].trimmingCharacters(in: .whitespaces)
            // Drop trailing count word before "DLC" if present (e.g. "V1.0.4 2 DLC")
            let tokens = prefix.split(separator: " ")
            if tokens.count >= 2, tokens.last?.allSatisfy(\.isNumber) == true {
                s = tokens.dropLast().joined(separator: " ")
            } else {
                s = prefix
            }
        }
        
        s = s.trimmingCharacters(in: .whitespacesAndNewlines)
        if s.hasPrefix("v") || s.hasPrefix("V") {
            s.removeFirst()
        }
        s = s.trimmingCharacters(in: .whitespacesAndNewlines)
        return s.isEmpty ? nil : s
    }
    
    /// Compares Switch NACP `display_version` (e.g. `"1.1.0"`, `"1.0.4"`, `"1.0.01"`)
    /// against extracted patch version (e.g. `"1.1"`, `"1.0.4"`, `"1.1.0-00"`, `"1.0.01"`).
    public static func versionsMatch(switchVer: String, patchVer: String) -> Bool {
        let a = normalizeRawToken(switchVer)
        let b = normalizeRawToken(patchVer)
        if a == b { return true }
        
        // Strip build suffix `-00` if otherwise identical (e.g. "1.1.0-00" vs "1.1.0")
        let aNoBuild = stripZeroBuildSuffix(a)
        let bNoBuild = stripZeroBuildSuffix(b)
        if aNoBuild == bNoBuild { return true }
        
        // Check dotted numeric components while preserving leading-zero distinctions like "01" vs "0":
        // "1.1" == "1.1.0" and "1.0" == "1.0.0", whereas "1.0.01" != "1.0.0" and "1.60" != "1.6.0".
        let aParts = aNoBuild.split(separator: ".").map(String.init)
        let bParts = bNoBuild.split(separator: ".").map(String.init)
        guard aParts.count >= 2, bParts.count >= 2,
              aParts.allSatisfy({ $0.allSatisfy(\.isNumber) }),
              bParts.allSatisfy({ $0.allSatisfy(\.isNumber) }) else {
            return false
        }
        
        let maxCount = max(aParts.count, bParts.count)
        for i in 0..<maxCount {
            let segA = i < aParts.count ? aParts[i] : "0"
            let segB = i < bParts.count ? bParts[i] : "0"
            if segA != segB {
                return false
            }
        }
        return true
    }
    
    private static func cleanDisplay(_ v: String) -> String {
        var t = v.trimmingCharacters(in: .whitespacesAndNewlines)
        if t.hasPrefix("v") || t.hasPrefix("V") { t.removeFirst() }
        return t.trimmingCharacters(in: .whitespacesAndNewlines)
    }
    
    private static func normalizeRawToken(_ v: String) -> String {
        cleanDisplay(v)
            .replacingOccurrences(of: " ", with: "")
            .lowercased()
    }
    
    private static func stripZeroBuildSuffix(_ v: String) -> String {
        if let dash = v.firstIndex(of: "-") {
            let suffix = v[v.index(after: dash)...]
            if !suffix.isEmpty && suffix.allSatisfy({ $0 == "0" }) {
                return String(v[..<dash])
            }
        }
        return v
    }
}
