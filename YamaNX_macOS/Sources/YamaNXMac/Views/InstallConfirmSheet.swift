import SwiftUI

public struct InstallConfirmSheet: View {
    public let confirmation: PendingInstallConfirmation
    public let onConfirm: () -> Void
    public let onCancel: () -> Void
    
    public init(
        confirmation: PendingInstallConfirmation,
        onConfirm: @escaping () -> Void,
        onCancel: @escaping () -> Void
    ) {
        self.confirmation = confirmation
        self.onConfirm = onConfirm
        self.onCancel = onCancel
    }
    
    public var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(spacing: 12) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.system(size: 28))
                    .foregroundStyle(.orange)
                
                Text(confirmation.title)
                    .font(.system(size: 17, weight: .bold))
            }
            
            Text(confirmation.message)
                .font(.system(size: 13))
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            
            HStack {
                Spacer()
                Button("Vazgeç") {
                    onCancel()
                }
                .keyboardShortcut(.cancelAction)
                
                Button(confirmation.confirmButtonTitle) {
                    onConfirm()
                }
                .buttonStyle(.borderedProminent)
                .tint(.orange)
                .keyboardShortcut(.defaultAction)
            }
            .padding(.top, 6)
        }
        .padding(24)
        .frame(width: 470)
    }
}
