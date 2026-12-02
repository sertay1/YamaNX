import SwiftUI

public struct MainWindowView: View {
    @StateObject private var viewModel = MacAppViewModel()
    
    public init() {}
    
    public var body: some View {
        VStack(spacing: 0) {
            connectionHeader
            
            if let banner = viewModel.statusBannerMessage {
                statusBanner(banner, isError: viewModel.isBannerError)
            }
            
            Divider()
            
            filterToolbar
            
            Divider()
            
            if viewModel.selectedTab == .gameInstaller {
                GameInstallerView(viewModel: viewModel)
            } else {
                contentList
            }
        }
        .frame(minWidth: 960, minHeight: 640)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .sheet(item: $viewModel.pendingConfirmation) { confirmation in
            InstallConfirmSheet(
                confirmation: confirmation,
                onConfirm: { viewModel.confirmPendingInstall() },
                onCancel: { viewModel.pendingConfirmation = nil }
            )
        }
    }
    
    // MARK: - Top DBI Connection Bar
    
    private var connectionHeader: some View {
        HStack(spacing: 14) {
            // App Badge & Title
            HStack(spacing: 10) {
                ZStack {
                    RoundedRectangle(cornerRadius: 10, style: .continuous)
                        .fill(LinearGradient(colors: [.cyan, .blue], startPoint: .topLeading, endPoint: .bottomTrailing))
                        .frame(width: 38, height: 38)
                    Image(systemName: "bolt.horizontal.circle.fill")
                        .font(.system(size: 20, weight: .bold))
                        .foregroundStyle(.white)
                }
                
                VStack(alignment: .leading, spacing: 2) {
                    Text("YamaNX macOS")
                        .font(.system(size: 16, weight: .bold))
                    Text("DBI USB Doğrudan Türkçe Yama Kurucu")
                        .font(.system(size: 11.5))
                        .foregroundStyle(.secondary)
                }
            }
            
            Divider()
                .frame(height: 28)
                .padding(.horizontal, 4)
            
            // Switch Live Status
            if let inv = viewModel.inventory, viewModel.isConnected {
                HStack(spacing: 8) {
                    Circle()
                        .fill(Color.green)
                        .frame(width: 9, height: 9)
                    
                    VStack(alignment: .leading, spacing: 2) {
                        Text(inv.mode.badgeTitle)
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundStyle(.green)
                        
                        let detectedGamesCount = max(inv.installedGames.count, inv.installedGameNamesFallback.count)
                        HStack(spacing: 8) {
                            if detectedGamesCount > 0 {
                                Text("\(detectedGamesCount) yüklü oyun")
                                Text("•")
                                Text("\(viewModel.switchGamesWithPatchesCount) Türkçe yama uygun")
                                Text("•")
                            }
                            Text("SD Boş: \(inv.formattedFreeSpace)")
                        }
                        .font(.system(size: 11.5))
                        .foregroundStyle(.secondary)
                    }
                }
            } else {
                HStack(spacing: 8) {
                    Circle()
                        .fill(Color.orange.opacity(0.85))
                        .frame(width: 9, height: 9)
                    
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Switch Bağlı Değil")
                            .font(.system(size: 13, weight: .semibold))
                        Text("Switch'te DBI → Run MTP responder ekranını açıp USB ile bağlayın")
                            .font(.system(size: 11.5))
                            .foregroundStyle(.secondary)
                    }
                }
            }
            
            Spacer()
            
            // Controls
            Toggle("Çakışan MTP'yi Kapat", isOn: $viewModel.autoCloseConflictingMTP)
                .toggleStyle(.checkbox)
                .font(.system(size: 11.5))
                .foregroundStyle(.secondary)
                .help("Bağlanırken USB hattını kilitleyen Android File Transfer Agent veya OpenMTP süreçlerini otomatik kapatır.")
            
            Button {
                Task { await viewModel.connectAndScan(silentIfDisconnected: false) }
            } label: {
                HStack(spacing: 6) {
                    if viewModel.isScanningSwitch {
                        ProgressView()
                            .controlSize(.small)
                    } else {
                        Image(systemName: viewModel.isConnected ? "arrow.clockwise" : "cable.connector")
                    }
                    Text(viewModel.isConnected ? "Switch'i Yenile" : "Switch'e Bağlan (DBI)")
                        .font(.system(size: 13, weight: .semibold))
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 5)
            }
            .buttonStyle(.borderedProminent)
            .tint(.cyan)
            .disabled(viewModel.isScanningSwitch || viewModel.isBusyWithTransfer)
            
            Menu {
                if viewModel.isConnected {
                    Button {
                        viewModel.disconnectSwitch()
                    } label: {
                        Label("Switch Bağlantısını Kes", systemImage: "eject")
                    }
                    Divider()
                }
                Button {
                    viewModel.chooseManualSDFolder()
                } label: {
                    Label("SD Kart Klasörünü Manuel Seç...", systemImage: "sdcard")
                }
                Button {
                    Task { await viewModel.refreshCatalogFromRemote(silent: false) }
                } label: {
                    Label("Yama Listesini Sunucudan Güncelle", systemImage: "icloud.and.arrow.down")
                }
            } label: {
                Image(systemName: "ellipsis.circle")
                    .font(.system(size: 16))
            }
            .menuStyle(.borderlessButton)
            .frame(width: 28)
            .disabled(viewModel.isBusyWithTransfer)
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 13)
        .background(Color.white.opacity(0.03))
    }
    
    // MARK: - Status Banner
    
    private func statusBanner(_ text: String, isError: Bool) -> some View {
        HStack(spacing: 10) {
            Image(systemName: isError ? "exclamationmark.octagon.fill" : "info.circle.fill")
                .foregroundStyle(isError ? Color.red : Color.cyan)
            Text(text)
                .font(.system(size: 12.5))
                .foregroundStyle(.primary)
                .lineLimit(2)
            Spacer()
            Button {
                viewModel.statusBannerMessage = nil
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 11, weight: .bold))
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.plain)
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 8)
        .background((isError ? Color.red : Color.cyan).opacity(0.13))
    }
    
    // MARK: - Tabs, Search & Sort
    
    private var filterToolbar: some View {
        HStack(spacing: 12) {
            // Segmented-like custom pills with live counts
            HStack(spacing: 6) {
                ForEach(BrowseTab.allCases) { tab in
                    tabButton(tab)
                }
            }
            
            Spacer()
            
            if viewModel.selectedTab != .gameInstaller {
                // Search box
                HStack(spacing: 6) {
                    Image(systemName: "magnifyingglass")
                        .foregroundStyle(.secondary)
                        .font(.system(size: 12.5))
                    TextField("Oyun adı, Title ID veya çevirmen ara...", text: $viewModel.searchQuery)
                        .textFieldStyle(.plain)
                        .font(.system(size: 13))
                    if !viewModel.searchQuery.isEmpty {
                        Button {
                            viewModel.searchQuery = ""
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .foregroundStyle(.secondary)
                        }
                        .buttonStyle(.plain)
                    }
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .frame(width: 240)
                .background(Color.white.opacity(0.06))
                .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
                
                // Sort picker
                Picker("", selection: $viewModel.sortOption) {
                    ForEach(CatalogSortOption.allCases) { opt in
                        Text(opt.rawValue).tag(opt)
                    }
                }
                .labelsHidden()
                .frame(width: 155)
            }
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 10)
    }
    
    private func tabButton(_ tab: BrowseTab) -> some View {
        let isSelected = viewModel.selectedTab == tab
        let count: Int = {
            switch tab {
            case .gameInstaller: return viewModel.gameQueue.count
            case .switchGames: return viewModel.switchGamesWithPatchesCount
            case .installedPatches: return viewModel.installedPatchesCount
            case .allPatches: return viewModel.allPatches.count
            case .favorites: return viewModel.favoritesCount
            }
        }()
        
        return Button {
            viewModel.selectedTab = tab
        } label: {
            HStack(spacing: 6) {
                Image(systemName: tab.icon)
                    .font(.system(size: 11.5))
                Text(tab.rawValue)
                    .font(.system(size: 12.5, weight: isSelected ? .semibold : .medium))
                Text("\(count)")
                    .font(.system(size: 11, weight: .semibold, design: .rounded))
                    .padding(.horizontal, 6)
                    .padding(.vertical, 1.5)
                    .background(isSelected ? Color.black.opacity(0.25) : Color.white.opacity(0.08))
                    .clipShape(Capsule())
            }
            .padding(.horizontal, 11)
            .padding(.vertical, 6)
            .background(isSelected ? Color.cyan : Color.white.opacity(0.05))
            .foregroundStyle(isSelected ? Color.black : Color.primary)
            .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
        }
        .buttonStyle(.plain)
    }
    
    // MARK: - Main Patch List
    
    @ViewBuilder
    private var contentList: some View {
        let items = viewModel.filteredPatches
        
        if viewModel.allPatches.isEmpty && viewModel.isLoadingCatalog {
            VStack(spacing: 12) {
                ProgressView()
                Text("Yama arşivi yükleniyor...")
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
        } else if items.isEmpty {
            emptyStateView
        } else {
            ScrollView {
                LazyVStack(spacing: 9) {
                    ForEach(items) { patch in
                        GameRowView(patch: patch, viewModel: viewModel)
                    }
                }
                .padding(.horizontal, 18)
                .padding(.vertical, 14)
            }
        }
    }
    
    private var emptyStateView: some View {
        VStack(spacing: 14) {
            if viewModel.selectedTab == .switchGames && !viewModel.isConnected {
                Image(systemName: "cable.connector.horizontal")
                    .font(.system(size: 42))
                    .foregroundStyle(.cyan)
                Text("Switch'inizi DBI ile Bağlayın")
                    .font(.system(size: 17, weight: .bold))
                Text("1. Switch'te DBI uygulamasını açıp \"Run MTP responder\" seçeneğine girin.\n2. USB kablosuyla Mac'e bağlayıp üstteki \"Switch'e Bağlan (DBI)\" butonuna tıklayın.\n\nKonsolunuzda yüklü oyunlar ve sürümleri otomatik kontrol edilip burada listelenecektir.")
                    .font(.system(size: 13))
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 520)
                
                Button {
                    Task { await viewModel.connectAndScan(silentIfDisconnected: false) }
                } label: {
                    Label("Switch'e Bağlan ve Oyunları Tara", systemImage: "cable.connector")
                        .font(.system(size: 13.5, weight: .semibold))
                        .padding(.horizontal, 14)
                        .padding(.vertical, 6)
                }
                .buttonStyle(.borderedProminent)
                .tint(.cyan)
                .padding(.top, 4)
            } else {
                Image(systemName: "magnifyingglass")
                    .font(.system(size: 36))
                    .foregroundStyle(.secondary)
                Text("Eşleşen Yama Bulunamadı")
                    .font(.system(size: 15, weight: .semibold))
                Text("Arama filtresini değiştirebilir veya \"Tüm Arşiv\" sekmesine geçebilirsiniz.")
                    .font(.system(size: 13))
                    .foregroundStyle(.secondary)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(32)
    }
}
