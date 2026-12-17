package org.eoslan.ui;

import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.EditBox;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.eoslan.EosLanClient;
import org.eoslan.JoinCode;

import java.util.ArrayList;
import java.util.List;

/** Small code-entry screen reached from the Multiplayer screen. */
public final class EosLanJoinScreen extends Screen {
    private final Screen parent;
    private EditBox codeBox;
    private Button connectButton;
    private String localError;
    private boolean lastBusy;

    public EosLanJoinScreen(Screen parent) {
        super(UiText.t("eoslan.join.title"));
        this.parent = parent;
    }

    @Override
    protected void init() {
        EosLanClient.onJoinScreenOpened();
        int cx = this.width / 2;

        UiWidgets.PanelWidget background = this.addRenderableWidget(new UiWidgets.PanelWidget(0x90000000));
        background.setPanelSize(this.width, this.height);

        this.addRenderableWidget(new UiWidgets.LinesWidget(
                this.font, 0, 22, this.width, this.font.lineHeight + 2, 0xFFFFFFFF,
                () -> List.of(UiText.t("eoslan.join.title"))
        ));

        String previous = this.codeBox == null ? "" : this.codeBox.getValue();
        int boxWidth = Math.max(120, Math.min(320, this.width - 40));
        this.codeBox = new EditBox(this.font, cx - boxWidth / 2, 80, boxWidth, 20, UiText.t("eoslan.join.hint"));
        this.codeBox.setMaxLength(160);
        this.codeBox.setHint(UiText.t("eoslan.join.hint"));
        this.codeBox.setValue(previous);
        this.codeBox.setResponder(value -> {
            this.localError = null;
            this.updateButtons();
        });
        this.addRenderableWidget(this.codeBox);

        this.addRenderableWidget(new UiWidgets.LinesWidget(
                this.font, 0, 112, this.width, 60, 0xFFE0E0E0,
                this::statusLines
        ));

        this.connectButton = this.addRenderableWidget(Button.builder(UiText.t("eoslan.button.connect"), button -> this.onConnect())
                .bounds(cx - 102, this.height - 58, 200, 20).build());
        this.addRenderableWidget(Button.builder(CommonComponents.GUI_BACK, button -> this.onClose())
                .bounds(cx - 102, this.height - 32, 200, 20).build());

        this.setInitialFocus(this.codeBox);
        this.updateButtons();
    }

    private List<Component> statusLines() {
        List<Component> lines = new ArrayList<>();
        if (this.localError != null) {
            lines.add(Component.literal(this.localError).withStyle(net.minecraft.ChatFormatting.RED));
        }
        lines.addAll(EosLanClient.joinStatusLines());
        return lines;
    }

    private void updateButtons() {
        if (this.codeBox == null || this.connectButton == null) {
            return;
        }
        boolean busy = EosLanClient.isJoinBusy();
        boolean hasText = !this.codeBox.getValue().trim().isEmpty();
        this.connectButton.active = !busy && hasText && EosLanClient.startupError() == null;
        if (this.lastBusy != busy) {
            this.lastBusy = busy;
            this.codeBox.setEditable(!busy);
        }
    }

    private void onConnect() {
        String value = this.codeBox.getValue();
        JoinCode code;
        try {
            code = JoinCode.parse(value);
        } catch (IllegalArgumentException e) {
            this.localError = e.getMessage();
            this.updateButtons();
            return;
        }
        this.localError = null;
        EosLanClient.requestJoin(code, this.parent);
        this.updateButtons();
    }

    @Override
    public void tick() {
        this.updateButtons();
    }

    @Override
    public void onClose() {
        EosLanClient.cancelJoin();
        ScreenHelper.setScreen(this.minecraft, this.parent);
    }
}
