import XCTest
@testable import YamaNXMac

final class YamaNXMacTests: XCTestCase {
    
    func testVersionMatcherExtractsAndMatchesSwitchFormats() {
        XCTAssertEqual(VersionMatcher.extractCoreVersion(from: "V1.1.2 - The Wise Ones DLC"), "1.1.2")
        XCTAssertEqual(VersionMatcher.extractCoreVersion(from: "V1.0.4 ve 2 DLCs"), "1.0.4")
        XCTAssertEqual(VersionMatcher.extractCoreVersion(from: "V 1.3.0"), "1.3.0")
        XCTAssertEqual(VersionMatcher.extractCoreVersion(from: "V1.1.0-00"), "1.1.0-00")
        XCTAssertNil(VersionMatcher.extractCoreVersion(from: ""))
        
        // NACP DisplayVersion "1.1.0" matches translator "V1.1"
        XCTAssertTrue(VersionMatcher.versionsMatch(switchVer: "1.1.0", patchVer: "1.1"))
        XCTAssertTrue(VersionMatcher.versionsMatch(switchVer: "1.1.0", patchVer: "1.1.0-00"))
        
        // Distinct versions must NOT falsely match
        XCTAssertFalse(VersionMatcher.versionsMatch(switchVer: "1.0.0", patchVer: "1.0.4"))
        XCTAssertFalse(VersionMatcher.versionsMatch(switchVer: "1.0.0", patchVer: "1.0.01"))
        XCTAssertFalse(VersionMatcher.versionsMatch(switchVer: "1.6.0", patchVer: "1.60"))
    }
    
    func testDBICSVParserResolvesActiveUpdateVersionAndDLCCount() {
        let csv = """
        Name,Title ID,Display Version,Version,Type,Storage,Size
        "A Hat in Time","010056E00853A000","1.0.0","0","Application","SD Card","14.4 GB"
        "A Hat in Time [Update]","010056E00853A800","1.0.4","262144","Update","SD Card","575 MB"
        "A Hat in Time DLC 1","010056E00853B001","0.0.1","65536","Addon","SD Card","200 MB"
        "A Hat in Time DLC 2","010056E00853B002","0.0.1","65536","Addon","SD Card","300 MB"
        """
        
        var games: [String: InstalledSwitchGame] = [:]
        DBIMTPService.parseInstalledApplicationsCSV(csv, into: &games)
        
        guard let game = games["010056E00853A000"] else {
            XCTFail("Expected base Title ID 010056E00853A000")
            return
        }
        XCTAssertEqual(game.titleName, "A Hat in Time")
        XCTAssertEqual(game.baseVersion, "1.0.0")
        XCTAssertEqual(game.updateVersion, "1.0.4")
        XCTAssertEqual(game.activeDisplayVersion, "1.0.4")
        XCTAssertEqual(game.dlcCount, 2)
        
        let compat = VersionMatcher.evaluate(
            patchVersionRaw: "V1.0.4 ve 2 DLCs",
            installedGame: game,
            isDeviceConnected: true,
            hasInstalledGamesInventory: true
        )
        XCTAssertEqual(compat, .compatible(switchVersion: "1.0.4", patchCoreVersion: "1.0.4"))
        
        let mismatch = VersionMatcher.evaluate(
            patchVersionRaw: "V1.0.5 ve 2 DLCs",
            installedGame: game,
            isDeviceConnected: true,
            hasInstalledGamesInventory: true
        )
        XCTAssertEqual(mismatch, .mismatch(switchVersion: "1.0.4", patchCoreVersion: "1.0.5"))
    }
    
    func testPatchStagerEntryRoutingMatchesSwitchMainCpp() {
        let tid = "010012101468C000"
        
        let romfsEntry = ZipEntryInfo(
            path: "Metroid Prime/010012101468c000/romfs/UI/UIMP1.pak",
            isDirectory: false,
            compressionMethod: 8,
            compressedSize: 10,
            uncompressedSize: 20,
            localHeaderOffset: 0
        )
        XCTAssertEqual(
            PatchStager.mapEntryToSDRelativePath(entry: romfsEntry, titleIdUpper: tid, archiveHasTitleIdFolder: true),
            "atmosphere/contents/010012101468C000/romfs/UI/UIMP1.pak"
        )
        
        let exefsFlat = ZipEntryInfo(
            path: "Wrapper/exefs_patches/ABCDEF1234.ips",
            isDirectory: false,
            compressionMethod: 0,
            compressedSize: 10,
            uncompressedSize: 10,
            localHeaderOffset: 0
        )
        XCTAssertEqual(
            PatchStager.mapEntryToSDRelativePath(entry: exefsFlat, titleIdUpper: tid, archiveHasTitleIdFolder: true),
            "atmosphere/exefs_patches/YamaNX_010012101468C000/ABCDEF1234.ips"
        )
        
        let junkImg = ZipEntryInfo(
            path: "010012101468C000/cover.jpg",
            isDirectory: false,
            compressionMethod: 0,
            compressedSize: 10,
            uncompressedSize: 10,
            localHeaderOffset: 0
        )
        XCTAssertNil(
            PatchStager.mapEntryToSDRelativePath(entry: junkImg, titleIdUpper: tid, archiveHasTitleIdFolder: true)
        )
        
        let bareRomfs = ZipEntryInfo(
            path: "Turkce Yama/romfs/loc/tr.bin",
            isDirectory: false,
            compressionMethod: 8,
            compressedSize: 10,
            uncompressedSize: 20,
            localHeaderOffset: 0
        )
        XCTAssertEqual(
            PatchStager.mapEntryToSDRelativePath(entry: bareRomfs, titleIdUpper: tid, archiveHasTitleIdFolder: false),
            "atmosphere/contents/010012101468C000/romfs/loc/tr.bin"
        )
    }
    
    func testSDVolumeInstallAndManifestUninstallPreservesOtherFiles() async throws {
        let fm = FileManager.default
        let fakeSD = fm.temporaryDirectory.appendingPathComponent("FakeSwitchSD_\(UUID().uuidString)")
        let stageDir = fm.temporaryDirectory.appendingPathComponent("FakeStage_\(UUID().uuidString)")
        defer {
            try? fm.removeItem(at: fakeSD)
            try? fm.removeItem(at: stageDir)
        }
        
        let tid = "010056E00853A000"
        // Pre-populate a cheat file in the same TitleID folder to verify uninstall preserves non-patch files
        let cheatURL = fakeSD.appendingPathComponent("atmosphere/contents/\(tid)/cheats/12345678.txt")
        try fm.createDirectory(at: cheatURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("cheat".utf8).write(to: cheatURL)
        
        // Prepare staged files
        let pakLocal = stageDir.appendingPathComponent("pak.bin")
        let manifestLocal = stageDir.appendingPathComponent("YamaNX_manifest.txt")
        try fm.createDirectory(at: stageDir, withIntermediateDirectories: true)
        try Data("turkish_data".utf8).write(to: pakLocal)
        
        let pakRel = "atmosphere/contents/\(tid)/romfs/data.pak"
        let manifestRel = "atmosphere/contents/\(tid)/YamaNX_manifest.txt"
        try Data("sdmc:/\(pakRel)\n".utf8).write(to: manifestLocal)
        
        let bundle = StagedPatchBundle(
            titleId: tid,
            stagingRootURL: stageDir,
            files: [
                StagedPatchFile(sdRelativePath: pakRel, localURL: pakLocal, fileSize: 12),
                StagedPatchFile(sdRelativePath: manifestRel, localURL: manifestLocal, fileSize: 20)
            ],
            totalBytes: 32
        )
        
        let sdService = SDVolumeService(volumeURL: fakeSD)
        try await sdService.installStagedBundle(bundle, cancellation: TransferCancellationToken()) { _, _ in }
        
        let snap1 = try await sdService.scanInventory(knownPatchTitleIds: [tid])
        XCTAssertEqual(snap1.installedPatches[tid], .installedWithManifest)
        XCTAssertTrue(fm.fileExists(atPath: fakeSD.appendingPathComponent(pakRel).path))
        
        // Uninstall via manifest: patch files & romfs dir must be deleted, cheat file must remain!
        try await sdService.uninstallPatch(titleId: tid) { _ in }
        XCTAssertFalse(fm.fileExists(atPath: fakeSD.appendingPathComponent(pakRel).path))
        XCTAssertFalse(fm.fileExists(atPath: fakeSD.appendingPathComponent(manifestRel).path))
        XCTAssertTrue(fm.fileExists(atPath: cheatURL.path))
    }
    
    func testSwitchPackageParserOrdersBaseUpdateAndDLCAndSkipsOlderUpdate() throws {
        let fm = FileManager.default
        let dir = fm.temporaryDirectory.appendingPathComponent("FakeGamePack_\(UUID().uuidString)")
        try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: dir) }
        
        let files = [
            "A Hat in Time DLC 2 [010056E00853B002][v0].nsz",
            "A Hat in Time [010056E00853A800][v65536][1.0.2].nsp",
            "A Hat in Time DLC 1 [010056E00853B001][v0].nsp",
            "A Hat in Time [010056E00853A000][v0].xci",
            "A Hat in Time [010056E00853A800][v262144][1.0.4].nsz",
            "._A Hat in Time [010056E00853A000][v0].xci" // macOS AppleDouble junk must be ignored
        ]
        for f in files {
            try Data("dummy_payload".utf8).write(to: dir.appendingPathComponent(f))
        }
        
        let queue = SwitchPackageParser.scanURLs([dir])
        XCTAssertEqual(queue.count, 5)
        
        // 0: Base Game
        XCTAssertEqual(queue[0].kind, .baseGame)
        XCTAssertEqual(queue[0].baseTitleId, "010056E00853A000")
        XCTAssertTrue(queue[0].isSelected)
        
        // 1: Older Update (auto-deselected!)
        XCTAssertEqual(queue[1].kind, .update)
        XCTAssertEqual(queue[1].rawVersion, 65536)
        XCTAssertFalse(queue[1].isSelected)
        
        // 2: Newer Update (selected!)
        XCTAssertEqual(queue[2].kind, .update)
        XCTAssertEqual(queue[2].rawVersion, 262144)
        XCTAssertEqual(queue[2].displayVersion, "1.0.4")
        XCTAssertTrue(queue[2].isSelected)
        
        // 3 & 4: DLC #1 then DLC #2
        XCTAssertEqual(queue[3].kind, .dlc(index: 1))
        XCTAssertTrue(queue[3].isSelected)
        XCTAssertEqual(queue[4].kind, .dlc(index: 2))
        XCTAssertTrue(queue[4].isSelected)
    }
    
    func testSwitchPackageParserExtractsTitleIdFromBinaryPFS0HeaderWhenRenamed() throws {
        let fm = FileManager.default
        let tempNsp = fm.temporaryDirectory.appendingPathComponent("isimsiz_guncelleme_\(UUID().uuidString).nsp")
        defer { try? fm.removeItem(at: tempNsp) }
        
        // Construct minimal valid PFS0 binary header with 1 `.tik` entry (`010056e00853a8000000000000000005.tik\0`)
        let tikName = Array("010056e00853a8000000000000000005.tik\0".utf8)
        var pfs0 = Data()
        pfs0.append(contentsOf: Array("PFS0".utf8))
        var numEntries: UInt32 = 1
        var strSize: UInt32 = UInt32(tikName.count)
        var reserved: UInt32 = 0
        withUnsafeBytes(of: &numEntries) { pfs0.append(contentsOf: $0) }
        withUnsafeBytes(of: &strSize) { pfs0.append(contentsOf: $0) }
        withUnsafeBytes(of: &reserved) { pfs0.append(contentsOf: $0) }
        
        // 24-byte PFS0 file entry: dataOffset(8) + dataSize(8) + strOffset(4) + reserved(4)
        pfs0.append(contentsOf: [UInt8](repeating: 0, count: 24))
        pfs0.append(contentsOf: tikName)
        pfs0.append(contentsOf: [0xDE, 0xAD, 0xBE, 0xEF])
        try pfs0.write(to: tempNsp)
        
        let parsed = SwitchPackageParser.inspectFile(tempNsp)
        XCTAssertNotNil(parsed)
        XCTAssertEqual(parsed?.packageTitleId, "010056E00853A800")
        XCTAssertEqual(parsed?.baseTitleId, "010056E00853A000")
        XCTAssertEqual(parsed?.kind, .update)
    }
}
