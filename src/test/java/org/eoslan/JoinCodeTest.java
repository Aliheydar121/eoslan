package org.eoslan;

import org.junit.jupiter.api.Test;

import java.util.Arrays;

import static org.junit.jupiter.api.Assertions.*;

class JoinCodeTest {
    private static final String PUID = "0123456789ABCDEF0123456789ABCDEF";

    @Test
    void roundTrips() {
        byte[] token = {1, 2, 3, 4, 5, 6, 7, 8};
        JoinCode code = new JoinCode(PUID, token);
        JoinCode parsed = JoinCode.parse(code.format());
        assertEquals(PUID, parsed.hostPuid());
        assertArrayEquals(token, parsed.token());
        assertEquals(44, code.encode().length());
        assertTrue(code.format().matches("[0-9A-Z]{4}(-[0-9A-Z]{4}){10}"));
    }

    @Test
    void acceptsPrefixLowercaseAndSeparators() {
        byte[] token = {(byte) 0xFF, 0, 0x7F, (byte) 0x80, 9, 8, 7, 6};
        JoinCode code = new JoinCode(PUID, token);
        String messy = "  eoslan " + code.format().toLowerCase().replace("-", " ");
        JoinCode parsed = JoinCode.parse(messy);
        assertEquals(PUID, parsed.hostPuid());
        assertArrayEquals(token, parsed.token());
    }

    @Test
    void rejectsTypos() {
        JoinCode code = new JoinCode(PUID, new byte[]{1, 2, 3, 4, 5, 6, 7, 8});
        String text = code.encode();
        char flipped = text.charAt(5) == 'Z' ? 'Y' : 'Z';
        String broken = text.substring(0, 5) + flipped + text.substring(6);
        // The flipped character must actually differ.
        assertNotEquals(text, broken);
        assertThrows(IllegalArgumentException.class, () -> JoinCode.parse(broken));
        assertThrows(IllegalArgumentException.class, () -> JoinCode.parse(""));
        assertThrows(IllegalArgumentException.class, () -> JoinCode.parse("EOSLAN"));
        assertThrows(IllegalArgumentException.class, () -> JoinCode.parse(text.substring(0, 40)));
    }

    @Test
    void rejectsInvalidConstruction() {
        assertThrows(IllegalArgumentException.class, () -> new JoinCode("short", new byte[8]));
        assertThrows(IllegalArgumentException.class, () -> new JoinCode(PUID, new byte[7]));
        assertThrows(IllegalArgumentException.class, () -> new JoinCode(PUID, null));
    }
}
