// Compare the material and UV data affected by BlenderImporter::ConvertMesh.
#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <fstream>
#include <iostream>

int main(int argc, char **argv) {
  if (argc < 3)
    return 2;
  std::ofstream out(argv[1], std::ios::binary);
  auto write = [&](const auto *p, unsigned n = 1) {
    if (n)
      out.write(reinterpret_cast<const char *>(p), sizeof(*p) * n);
  };
  for (int i = 2; i < argc; ++i) {
    std::cerr << "file " << argv[i] << std::endl;
    Assimp::Importer im;
    const auto *s = im.ReadFile(argv[i], 0);
    std::cout << argv[i];
    if (!s) {
      std::cout << " ERR " << im.GetErrorString() << std::endl;
      continue;
    }
    std::cout << " OK " << s->mNumMeshes << " " << s->mNumMaterials << " "
              << s->mNumTextures << " " << s->mNumAnimations << std::endl;
    write(&s->mNumMaterials);
    for (unsigned j = 0; j < s->mNumMaterials; ++j) {
      const auto &m = *s->mMaterials[j];
      write(&m.mNumProperties);
      for (unsigned k = 0; k < m.mNumProperties; ++k) {
        const auto &p = *m.mProperties[k];
        write(&p.mKey.length);
        write(p.mKey.data, p.mKey.length);
        write(&p.mSemantic);
        write(&p.mIndex);
        write(&p.mType);
        write(&p.mDataLength);
        write(p.mData, p.mDataLength);
      }
    }
    write(&s->mNumMeshes);
    for (unsigned j = 0; j < s->mNumMeshes; ++j) {
      const auto &m = *s->mMeshes[j];
      write(&m.mMaterialIndex);
      write(&m.mNumVertices);
      write(m.mVertices, m.mNumVertices);
      const bool normals = m.HasNormals();
      write(&normals);
      if (normals)
        write(m.mNormals, m.mNumVertices);
      for (unsigned channel = 0; channel < AI_MAX_NUMBER_OF_TEXTURECOORDS;
           ++channel) {
        const bool present = m.HasTextureCoords(channel);
        write(&present);
        if (present) {
          write(&m.mNumUVComponents[channel]);
          write(m.mTextureCoords[channel], m.mNumVertices);
        }
      }
      write(&m.mNumFaces);
      for (unsigned k = 0; k < m.mNumFaces; ++k) {
        const auto &face = m.mFaces[k];
        write(&face.mNumIndices);
        write(face.mIndices, face.mNumIndices);
      }
    }
  }
  out.close();
  return out.good() ? 0 : 1;
}
