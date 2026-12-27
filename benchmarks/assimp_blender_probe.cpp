#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <fstream>
#include <iostream>
int main(int argc, char **argv) {
  for (int i = 1; i < argc; ++i) {
    Assimp::Importer im;
    const auto *s = im.ReadFile(argv[i], 0);
    std::cout << argv[i] << " ";
    if (!s) {
      std::cout << "ERR " << im.GetErrorString() << std::endl;
      continue;
    }
    std::cout << "OK " << s->mNumMeshes << " " << s->mNumMaterials << " "
              << s->mNumTextures << " " << s->mNumAnimations << std::endl;
    for (unsigned j = 0; j < s->mNumMeshes; ++j) {
      auto m = s->mMeshes[j];
      auto write = [](auto *ptr, unsigned count) {
        if (ptr)
          std::cerr.write(reinterpret_cast<const char *>(ptr),
                          count * sizeof(*ptr));
      };
      write(&m->mNumVertices, 1);
      write(&m->mNumFaces, 1);
      write(&m->mMaterialIndex, 1);
      write(m->mVertices, m->mNumVertices);
      write(m->mNormals, m->mNumVertices);
      for (unsigned k = 0; k < m->mNumFaces; ++k) {
        auto &f = m->mFaces[k];
        write(&f.mNumIndices, 1);
        write(f.mIndices, f.mNumIndices);
      }
    }
  }
}
