package org.eoslan.ui;

import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.AbstractWidget;
import net.minecraft.client.gui.narration.NarrationElementOutput;
import net.minecraft.network.chat.Component;

import java.util.List;
import java.util.function.Supplier;

/**
 * Tiny render-only widgets. They deliberately implement both the 26.1-26.3 and the 26.4 render
 * method shapes so one jar works on every supported Minecraft version.
 */
final class UiWidgets {
    private UiWidgets() {
    }

    static final class PanelWidget extends AbstractWidget {
        private final int color;

        PanelWidget(int color) {
            super(0, 0, 0, 0, Component.empty());
            this.color = color;
            this.active = false;
        }

        void setPanelSize(int width, int height) {
            this.setWidth(width);
            this.setHeight(height);
            this.setX(0);
            this.setY(0);
        }

        private void draw(GuiGraphicsExtractor graphics) {
            graphics.fill(this.getX(), this.getY(), this.getX() + this.getWidth(), this.getY() + this.getHeight(), this.color);
        }

        protected void extractWidgetRenderState(GuiGraphicsExtractor graphics) {
            this.draw(graphics);
        }

        protected void extractWidgetRenderState(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
            this.draw(graphics);
        }

        @Override
        protected void updateWidgetNarration(NarrationElementOutput output) {
        }
    }

    static final class LinesWidget extends AbstractWidget {
        private final Font font;
        private final Supplier<List<Component>> lines;
        private final int color;

        LinesWidget(Font font, int x, int y, int width, int height, int color, Supplier<List<Component>> lines) {
            super(x, y, width, height, Component.empty());
            this.font = font;
            this.lines = lines;
            this.color = color;
            this.active = false;
        }

        private void draw(GuiGraphicsExtractor graphics) {
            int lineY = this.getY();
            for (Component line : this.lines.get()) {
                graphics.centeredText(this.font, line, this.getX() + this.getWidth() / 2, lineY, this.color);
                lineY += this.font.lineHeight + 2;
            }
        }

        protected void extractWidgetRenderState(GuiGraphicsExtractor graphics) {
            this.draw(graphics);
        }

        protected void extractWidgetRenderState(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
            this.draw(graphics);
        }

        @Override
        protected void updateWidgetNarration(NarrationElementOutput output) {
        }
    }

}
