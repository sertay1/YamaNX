import SwiftUI

public struct GameRowView: View {
    public let patch: Patch
    @ObservedObject public var viewModel: MacAppViewModel
    
    public init(patch: Patch, viewModel: MacAppViewModel) {
        self.patch = patch
        self.viewModel = viewModel
    }
    
    private var isTransferringThisRow: Bool {
        viewModel.activePatchId == patch.titleId
    }
    
    public var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: 14) {
                CoverThumbnailView(titleId: patch.titleId)
                
                // Left/Center Metadata
                VStack(alignment: .leading, spacing: 5) {
                    HStack(spacing: 8) {
                        Text(patch.name)
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundStyle(.primary)
                            .lineLimit(1)
                        
                        Button {
                            viewModel.toggleFavorite(patch)
                        } label: {
                            Image(systemName: patch.isFavorited ? "star.fill" : "star")
                                .font(.system(size: 12))
                                .foregroundStyle(patch.isFavorited ? Color.yellow : Color.secondary.opacity(0.6))
                        }
                        .buttonStyle(.plain)
                        .help(patch.isFavorited ? "Favorilerden Çıkar" : "Favorilere Ekle")
                    }
                    
                    HStack(spacing: 8) {
                        Text(patch.titleId)
                            .font(.system(size: 11, design: .monospaced))
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(Color.white.opacity(0.07))
                            .clipShape(RoundedRectangle(cornerRadius: 4))
                            .foregroundStyle(.secondary)
                        
                        Label(patch.translator, systemImage: "person.fill")
                            .font(.system(size: 12))
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                        
                        if !patch.patchVersion.isEmpty {
                            Label(patch.patchVersion, systemImage: "tag.fill")
                                .font(.system(size: 12))
                                .foregroundStyle(.secondary)
                                .lineLimit(1)
                        }
                        
                        Label(patch.size, systemImage: "internaldrive")
                            .font(.system(size: 12))
                            .foregroundStyle(.secondary)
                    }
                    
                    // Switch Game Presence & Version Verification Badge
                    compatibilityBadge
                }
                
                Spacer(minLength: 12)
                
                // Right Action Controls
                actionControls
            }
            
            // Inline Progress Bar when installing/uninstalling this game
            if isTransferringThisRow {
                VStack(alignment: .leading, spacing: 4) {
                    ProgressView(value: viewModel.transferProgress, total: 1.0)
                        .progressViewStyle(.linear)
                        .tint(.cyan)
                    
                    HStack {
                        Text(viewModel.transferStatus)
                            .font(.system(size: 11))
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                        Spacer()
                        Text("%\(Int(viewModel.transferProgress * 100))")
                            .font(.system(size: 11, weight: .medium, design: .monospaced))
                            .foregroundStyle(.cyan)
                    }
                }
                .padding(.top, 2)
            }
        }
        .padding(12)
        .background(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .fill(Color.white.opacity(isTransferringThisRow ? 0.08 : 0.04))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .stroke(borderColor, lineWidth: 1)
        )
    }
    
    private var borderColor: Color {
        if isTransferringThisRow { return Color.cyan.opacity(0.5) }
        if patch.installState.isInstalled { return Color.green.opacity(0.30) }
        return Color.white.opacity(0.07)
    }
    
    @ViewBuilder
    private var compatibilityBadge: some View {
        switch patch.compatibility {
        case .compatible(let switchVer, _):
            HStack(spacing: 5) {
                Image(systemName: "checkmark.circle.fill")
                Text("Switch'te Yüklü (v\(switchVer)) • Yama Sürümü ile Tam Uyumlu")
                if patch.switchDlcCount > 0 {
                    Text("• \(patch.switchDlcCount) DLC")
                }
            }
            .font(.system(size: 11.5, weight: .medium))
            .foregroundStyle(Color.green)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(Color.green.opacity(0.13))
            .clipShape(Capsule())
            
        case .mismatch(let switchVer, let patchCoreVer):
            HStack(spacing: 5) {
                Image(systemName: "exclamationmark.triangle.fill")
                Text("Sürüm Farklı — Switch: v\(switchVer) ≠ Yama: v\(patchCoreVer)")
            }
            .font(.system(size: 11.5, weight: .medium))
            .foregroundStyle(Color.orange)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(Color.orange.opacity(0.14))
            .clipShape(Capsule())
            
        case .patchVersionUnspecified(let switchVer):
            HStack(spacing: 5) {
                Image(systemName: "info.circle.fill")
                Text("Switch'te Yüklü (v\(switchVer)) • Yama Sürümü Belirtilmemiş")
            }
            .font(.system(size: 11.5, weight: .medium))
            .foregroundStyle(Color.cyan)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(Color.cyan.opacity(0.13))
            .clipShape(Capsule())
            
        case .switchVersionUnknown(let patchCoreVer):
            if patch.gameInstalledOnSwitch {
                HStack(spacing: 5) {
                    Image(systemName: "checkmark.circle.fill")
                    if let rawVer = patch.switchRawVersion {
                        let buildText = rawVer == 0 ? "Temel (v0)" : "Build v\(rawVer)"
                        Text(patchCoreVer.isEmpty
                             ? "Switch'te Yüklü (\(buildText))"
                             : "Switch'te Yüklü (\(buildText)) • Hedef Yama: v\(patchCoreVer)")
                    } else {
                        Text(patchCoreVer.isEmpty
                             ? "Switch'te Yüklü"
                             : "Switch'te Yüklü • Hedef Yama: v\(patchCoreVer)")
                    }
                    if patch.switchDlcCount > 0 {
                        Text("• \(patch.switchDlcCount) DLC")
                    }
                }
                .font(.system(size: 11.5, weight: .medium))
                .foregroundStyle(Color.cyan)
                .padding(.horizontal, 8)
                .padding(.vertical, 3)
                .background(Color.cyan.opacity(0.13))
                .clipShape(Capsule())
            } else {
                Text("Otomatik sürüm kontrolü için switch/prod.keys gerekir")
                    .font(.system(size: 11))
                    .foregroundStyle(.secondary)
            }
            
        case .gameNotInstalled:
            HStack(spacing: 5) {
                Image(systemName: "minus.circle")
                Text("Switch'inizde Yüklü Değil")
            }
            .font(.system(size: 11))
            .foregroundStyle(.secondary)
            
        case .deviceDisconnected:
            HStack(spacing: 5) {
                Image(systemName: "cable.connector")
                Text("Oyun ve sürüm doğrulaması için DBI ile Switch'i bağlayın")
            }
            .font(.system(size: 11))
            .foregroundStyle(.secondary.opacity(0.8))
        }
    }
    
    @ViewBuilder
    private var actionControls: some View {
        if isTransferringThisRow {
            Button(role: .destructive) {
                viewModel.cancelActiveTransfer()
            } label: {
                Label("İptal", systemImage: "xmark.circle.fill")
                    .font(.system(size: 12.5, weight: .semibold))
            }
            .buttonStyle(.bordered)
        } else if patch.installState == .installedWithManifest {
            HStack(spacing: 8) {
                HStack(spacing: 4) {
                    Image(systemName: "checkmark.seal.fill")
                    Text("YamaNX Kurulu")
                }
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.green)
                .padding(.horizontal, 9)
                .padding(.vertical, 5)
                .background(Color.green.opacity(0.14))
                .clipShape(Capsule())
                
                Menu {
                    Button {
                        viewModel.requestInstall(patch)
                    } label: {
                        Label("Yamayı Yeniden Kur / Güncelle", systemImage: "arrow.clockwise")
                    }
                    Button {
                        viewModel.downloadRawPatchZip(patch)
                    } label: {
                        Label("Ham ZIP Olarak Mac'e İndir...", systemImage: "arrow.down.doc")
                    }
                    Divider()
                    Button(role: .destructive) {
                        viewModel.uninstall(patch)
                    } label: {
                        Label("Yamayı Switch'ten Kaldır", systemImage: "trash")
                    }
                } label: {
                    Image(systemName: "ellipsis.circle")
                        .font(.system(size: 16))
                }
                .menuStyle(.borderlessButton)
                .frame(width: 26)
                .disabled(viewModel.isBusyWithTransfer)
            }
        } else if patch.installState == .installedManual {
            HStack(spacing: 8) {
                HStack(spacing: 4) {
                    Image(systemName: "folder.badge.questionmark")
                    Text("SD'de Mod/Yama Var")
                }
                .font(.system(size: 11.5, weight: .semibold))
                .foregroundStyle(.yellow)
                .padding(.horizontal, 8)
                .padding(.vertical, 5)
                .background(Color.yellow.opacity(0.14))
                .clipShape(Capsule())
                .help("SD karttaki atmosphere/contents/\(patch.titleId)/romfs klasöründe daha önce elle kurulmuş bir mod veya dil dosyası bulundu (YamaNX_manifest.txt yok).")
                
                Button {
                    viewModel.requestInstall(patch)
                } label: {
                    Text("Üstüne Kur")
                        .font(.system(size: 12, weight: .semibold))
                }
                .buttonStyle(.borderedProminent)
                .tint(.cyan)
                .disabled(viewModel.isBusyWithTransfer)
                
                Menu {
                    Button {
                        viewModel.downloadRawPatchZip(patch)
                    } label: {
                        Label("Ham ZIP Olarak Mac'e İndir...", systemImage: "arrow.down.doc")
                    }
                    Divider()
                    Button(role: .destructive) {
                        viewModel.uninstall(patch)
                    } label: {
                        Label("SD'deki Mevcut Mod/Yama Klasörünü Sil", systemImage: "trash")
                    }
                } label: {
                    Image(systemName: "ellipsis.circle")
                        .font(.system(size: 16))
                }
                .menuStyle(.borderlessButton)
                .frame(width: 26)
                .disabled(viewModel.isBusyWithTransfer)
            }
        } else {
            let isMismatch = {
                if case .mismatch = patch.compatibility { return true }
                return false
            }()
            
            HStack(spacing: 7) {
                Button {
                    viewModel.downloadRawPatchZip(patch)
                } label: {
                    Image(systemName: "arrow.down.doc")
                        .font(.system(size: 13.5, weight: .medium))
                        .padding(.horizontal, 8)
                        .padding(.vertical, 7)
                }
                .buttonStyle(.bordered)
                .help("Ham yama dosyasını (.zip) Switch'e kurmadan doğrudan Mac'e indir")
                .disabled(viewModel.isBusyWithTransfer)
                
                Button {
                    viewModel.requestInstall(patch)
                } label: {
                    HStack(spacing: 6) {
                        Image(systemName: isMismatch ? "exclamationmark.arrow.trianglehead.2.clockwise.rotate.90" : "arrow.down.to.line.compact")
                        Text(isMismatch ? "Yine de Kur" : "Tek Tıkla Kur")
                            .font(.system(size: 13, weight: .semibold))
                    }
                    .padding(.horizontal, 12)
                    .padding(.vertical, 7)
                }
                .buttonStyle(.borderedProminent)
                .tint(isMismatch ? .orange : .cyan)
                .disabled(viewModel.isBusyWithTransfer)
            }
        }
    }
}
