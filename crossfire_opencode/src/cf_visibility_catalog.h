#pragma once
#include <array>
#include <cstdint>

// Catálogo de assets de geometria estática para cf_visibility::Loader.
// Gere as entradas com tools/extract_vis.py sobre a instalação real do CrossFire:
//   python tools/extract_vis.py "C:\Smilegate\CrossFire" > src/cf_visibility_catalog.h
//
// Enquanto o catálogo estiver vazio, Loader::query() retorna 0 (sem dados)
// e vischeck.cpp faz fallback automático para o teste de frustum.
namespace cf_visibility {

struct Asset {
    const char* name;      // nome do mapa em minúsculas, sem extensão
    const char* archive;   // caminho relativo ao diretório do jogo
    uint64_t    offset;    // offset em bytes dentro do arquivo .rez
    uint32_t    size;      // tamanho comprimido em bytes
    uint32_t    decoded;   // tamanho descomprimido (== size se já decodificado)
    uint32_t    crc;       // CRC-32 dos bytes comprimidos
};

// shortcut: catálogo vazio, preencher após extrair geometria dos .rez do jogo.
inline const std::array<Asset, 0> assets{};

} // namespace cf_visibility
