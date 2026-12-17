package org.eoslan;

import java.security.SecureRandom;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.Locale;

/**
 * Encodes and decodes the EOSLAN share code.
 *
 * <p>The code contains everything a guest needs to reach the host: the host's EOS Product User ID
 * (16 bytes) and a random per-session 64-bit secret used to authenticate the tunnel. It is encoded
 * with Crockford Base32 (no ambiguous I/L/O/U characters) and protected by a CRC-16 so typos are
 * reported immediately instead of causing a mysterious connection failure.</p>
 */
public final class JoinCode {
    public static final int VERSION = 1;
    public static final int TOKEN_BYTES = 8;
    private static final int PUID_BYTES = 16;
    private static final int DATA_BYTES = 1 + PUID_BYTES + TOKEN_BYTES; // version + puid + token
    private static final int TOTAL_BYTES = DATA_BYTES + 2; // + crc16
    private static final int CHARS = (TOTAL_BYTES * 8 + 4) / 5; // 44
    private static final char[] ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ".toCharArray();
    private static final SecureRandom RANDOM = new SecureRandom();

    private final String hostPuid;
    private final byte[] token;

    public JoinCode(String hostPuid, byte[] token) {
        if (hostPuid == null || !hostPuid.matches("[0-9a-fA-F]{32}")) {
            throw new IllegalArgumentException("Invalid product user id");
        }
        if (token == null || token.length != TOKEN_BYTES) {
            throw new IllegalArgumentException("Invalid token length");
        }
        this.hostPuid = hostPuid.toUpperCase(Locale.ROOT);
        this.token = token.clone();
    }

    public static JoinCode generate(String hostPuid) {
        byte[] token = new byte[TOKEN_BYTES];
        RANDOM.nextBytes(token);
        return new JoinCode(hostPuid, token);
    }

    public String hostPuid() {
        return hostPuid;
    }

    public byte[] token() {
        return token.clone();
    }

    public String format() {
        String normalized = encode();
        StringBuilder out = new StringBuilder(normalized.length() + 16);
        for (int i = 0; i < normalized.length(); i++) {
            if (i > 0 && i % 4 == 0) {
                out.append('-');
            }
            out.append(normalized.charAt(i));
        }
        return out.toString();
    }

    public String encode() {
        byte[] data = new byte[TOTAL_BYTES];
        data[0] = (byte) VERSION;
        byte[] puidBytes = HexFormat.of().parseHex(hostPuid);
        System.arraycopy(puidBytes, 0, data, 1, PUID_BYTES);
        System.arraycopy(token, 0, data, 1 + PUID_BYTES, TOKEN_BYTES);
        int crc = crc16(data, DATA_BYTES);
        data[DATA_BYTES] = (byte) (crc >>> 8);
        data[DATA_BYTES + 1] = (byte) crc;

        StringBuilder out = new StringBuilder(CHARS);
        for (int i = 0; i < CHARS; i++) {
            int value = 0;
            for (int j = 0; j < 5; j++) {
                int bitIndex = i * 5 + j;
                int bit = 0;
                if (bitIndex < TOTAL_BYTES * 8) {
                    bit = (data[bitIndex >>> 3] >>> (7 - (bitIndex & 7))) & 1;
                }
                value = (value << 1) | bit;
            }
            out.append(ALPHABET[value]);
        }
        return out.toString();
    }

    public static JoinCode parse(String input) {
        if (input == null) {
            throw new IllegalArgumentException("Enter a join code");
        }
        String compact = input.trim().toUpperCase(Locale.ROOT);
        StringBuilder cleaned = new StringBuilder(compact.length());
        for (int i = 0; i < compact.length(); i++) {
            char c = compact.charAt(i);
            if (Character.isLetterOrDigit(c)) {
                cleaned.append(c);
            }
        }
        if (cleaned.length() >= 6 && cleaned.substring(0, 6).equals("EOSLAN")) {
            cleaned.delete(0, 6);
        }
        StringBuilder normalized = new StringBuilder(cleaned.length());
        for (int i = 0; i < cleaned.length(); i++) {
            char c = cleaned.charAt(i);
            switch (c) {
                case 'O' -> c = '0';
                case 'I', 'L' -> c = '1';
                default -> {
                }
            }
            if (alphabetIndex(c) < 0) {
                throw new IllegalArgumentException("Invalid join code");
            }
            normalized.append(c);
        }
        if (normalized.length() != CHARS) {
            throw new IllegalArgumentException("Join code has the wrong length");
        }

        byte[] data = new byte[TOTAL_BYTES];
        for (int i = 0; i < normalized.length(); i++) {
            int value = alphabetIndex(normalized.charAt(i));
            for (int j = 0; j < 5; j++) {
                int bitIndex = i * 5 + j;
                int bit = (value >>> (4 - j)) & 1;
                if (bitIndex >= TOTAL_BYTES * 8) {
                    if (bit != 0) {
                        throw new IllegalArgumentException("Invalid join code");
                    }
                } else if (bit != 0) {
                    data[bitIndex >>> 3] |= (byte) (1 << (7 - (bitIndex & 7)));
                }
            }
        }
        if ((data[0] & 0xFF) != VERSION) {
            throw new IllegalArgumentException("Unsupported join code version");
        }
        int expected = ((data[DATA_BYTES] & 0xFF) << 8) | (data[DATA_BYTES + 1] & 0xFF);
        int actual = crc16(data, DATA_BYTES);
        if (expected != actual) {
            throw new IllegalArgumentException("Join code is invalid or mistyped");
        }
        String puid = HexFormat.of().withUpperCase().formatHex(Arrays.copyOfRange(data, 1, 1 + PUID_BYTES));
        byte[] token = Arrays.copyOfRange(data, 1 + PUID_BYTES, 1 + PUID_BYTES + TOKEN_BYTES);
        return new JoinCode(puid, token);
    }

    private static int alphabetIndex(char c) {
        for (int i = 0; i < ALPHABET.length; i++) {
            if (ALPHABET[i] == c) {
                return i;
            }
        }
        return -1;
    }

    private static int crc16(byte[] data, int length) {
        int crc = 0xFFFF;
        for (int i = 0; i < length; i++) {
            crc ^= (data[i] & 0xFF) << 8;
            for (int bit = 0; bit < 8; bit++) {
                if ((crc & 0x8000) != 0) {
                    crc = (crc << 1) ^ 0x1021;
                } else {
                    crc <<= 1;
                }
                crc &= 0xFFFF;
            }
        }
        return crc;
    }
}
