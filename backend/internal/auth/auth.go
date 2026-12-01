package auth

import (
        "crypto/rand"
        "crypto/sha256"
        "crypto/subtle"
        "encoding/base64"
        "encoding/hex"
)

func RandomToken(nBytes int) (string, error) {
        b := make([]byte, nBytes)
        if _, err := rand.Read(b); err != nil {
                return "", err
        }
        return hex.EncodeToString(b), nil
}

func SessionToken() (string, error) {
        b := make([]byte, 32)
        if _, err := rand.Read(b); err != nil {
                return "", err
        }
        return base64.RawURLEncoding.EncodeToString(b), nil
}

func CheckPassword(provided, expected string) bool {
        // constant-time compare on hashes to avoid leaking length via early exit on raw strings of equal hash size
        a := sha256.Sum256([]byte(provided))
        b := sha256.Sum256([]byte(expected))
        return subtle.ConstantTimeCompare(a[:], b[:]) == 1
}
