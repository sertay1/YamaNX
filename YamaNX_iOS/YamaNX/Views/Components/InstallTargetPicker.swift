import SwiftUI

/// Kurulum hedefi: bu cihazdaki MeloNX ya da kabloyla bağlı Switch. Seçim hatırlanır
struct InstallTargetPicker: View {
    @ObservedObject var viewModel: AppViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 4) {
                option(.meloNX, "MeloNX")
                option(.switchCable, "Switch (kabloyla)")
            }
            .padding(4)
            .yxCardStyle(radius: 16)

            if viewModel.installTarget == .switchCable {
                Text("Switch'te YamaNX › Ayarlar › Kabloyla Yama Al ekranını aç, iPhone'u USB-C kabloyla doğrudan bağla. Lightning girişli iPhone'larda Apple'ın USB kamera adaptörü gerekir.")
                    .font(.system(size: 12))
                    .foregroundColor(Theme.textMuted)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.horizontal, 4)
            }
        }
        .disabled(viewModel.downloadingPatchId != nil)
    }

    private func option(_ target: InstallTarget, _ title: String) -> some View {
        let selected = viewModel.installTarget == target
        return Button {
            viewModel.setInstallTarget(target)
        } label: {
            Text(title)
                .font(.system(size: 13, weight: .bold))
                .foregroundColor(selected ? .white : Theme.textMuted)
                .frame(maxWidth: .infinity)
                .padding(.vertical, 10)
                .background(selected ? Theme.primaryRed.opacity(0.3) : Color.clear)
                .clipShape(RoundedRectangle(cornerRadius: 12))
                .overlay(
                    RoundedRectangle(cornerRadius: 12)
                        .stroke(selected ? Theme.primaryRed.opacity(0.7) : Color.clear, lineWidth: 1)
                )
        }
        .buttonStyle(PlainButtonStyle())
    }
}
