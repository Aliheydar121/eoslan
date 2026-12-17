package org.eoslan.ui;

import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.eoslan.EosLanClient;

import java.util.List;

/** Minimal hosting panel shown from the in-game pause menu. */
public final class EosLanHostScreen extends Screen {
    private final Screen parent;
    private Button startButton;
    private Button copyButton;

    public EosLanHostScreen(Screen parent) {
        super(UiText.t("eoslan.host.title"));
        this.parent = parent;
    }

    @Override
    protected void init() {
        EosLanClient.onHostScreenOpened();
        int cx = this.width / 2;

        UiWidgets.PanelWidget background = this.addRenderableWidget(new UiWidgets.PanelWidget(0x90000000));
        background.setPanelSize(this.width, this.height);

        this.addRenderableWidget(new UiWidgets.LinesWidget(
                this.font, 0, 22, this.width, this.font.lineHeight + 2, 0xFFFFFFFF,
                () -> List.of(UiText.t("eoslan.host.title"))
        ));
        this.addRenderableWidget(new UiWidgets.LinesWidget(
                this.font, 0, 44, this.width, 80, 0xFFE0E0E0,
                EosLanClient::hostStatusLines
        ));
        this.addRenderableWidget(new UiWidgets.LinesWidget(
                this.font, 0, 90, this.width, 48, 0xFFFFFFFF,
                EosLanClient::hostCodeLines
        ));

        this.startButton = this.addRenderableWidget(Button.builder(UiText.t("eoslan.button.start_hosting"), button -> {
            if (EosLanClient.isHosting()) {
                EosLanClient.requestHostStop();
            } else {
                EosLanClient.requestHostStart();
            }
            this.updateButtons();
        }).bounds(cx - 102, this.height - 56, 98, 20).build());

        this.copyButton = this.addRenderableWidget(Button.builder(UiText.t("eoslan.button.copy_code"), button -> {
            String code = EosLanClient.hostCodeDisplay();
            if (code != null) {
                this.minecraft.keyboardHandler.setClipboard(code);
                EosLanClient.notifyCodeCopied();
            }
            this.updateButtons();
        }).bounds(cx + 4, this.height - 56, 98, 20).build());

        this.addRenderableWidget(Button.builder(CommonComponents.GUI_BACK, button -> this.onClose())
                .bounds(cx - 100, this.height - 32, 200, 20).build());
        this.updateButtons();
    }

    private void updateButtons() {
        boolean hosting = EosLanClient.isHosting();
        if (this.startButton != null) {
            this.startButton.setMessage(UiText.t(hosting ? "eoslan.button.stop_hosting" : "eoslan.button.start_hosting"));
            this.startButton.active = hosting || EosLanClient.startupError() == null;
        }
        if (this.copyButton != null) {
            this.copyButton.active = EosLanClient.hasHostCode();
        }
    }

    @Override
    public void tick() {
        this.updateButtons();
    }

    @Override
    public void onClose() {
        EosLanClient.cancelHostRequestIfPending();
        ScreenHelper.setScreen(this.minecraft, this.parent);
    }
}
