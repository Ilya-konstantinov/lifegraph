// Exercise ConvertMeshes with a real Assimp logger. Capture only the affected
// message, without a platform-dependent thread ID.
#include <assimp/DefaultLogger.hpp>
#include <assimp/Importer.hpp>
#include <assimp/LogStream.hpp>
#include <assimp/scene.h>
#include <cstring>
#include <fstream>
#include <iostream>

class Counts : public Assimp::LogStream {
public:
  void write(const char *text) override {
    if (const char *p = std::strstr(text, "DXF: Unexpanded polycount is "))
      std::cout << p;
  }
};

int main(int argc, char **argv) {
  if (argc < 4)
    return 2;
  const bool logging = std::string(argv[1]) == "verbose";
  if (logging) {
    auto *logger =
        Assimp::DefaultLogger::create("", Assimp::Logger::VERBOSE, 0);
    if (!logger->attachStream(new Counts, Assimp::Logger::Debugging))
      return 3;
  }
  if (logging == Assimp::DefaultLogger::isNullLogger())
    return 4;
  std::ofstream out(argv[2], std::ios::binary);
  auto write = [&](const auto *p, unsigned n = 1) {
    if (n)
      out.write(reinterpret_cast<const char *>(p), n * sizeof(*p));
  };
  auto name = [&](const aiString &s) {
    write(&s.length);
    write(s.data, s.length);
  };
  for (int i = 3; i < argc; ++i) {
    std::cout << "file " << argv[i] << '\n';
    std::cerr << "file " << argv[i] << '\n';
    Assimp::Importer im;
    const auto *s = im.ReadFile(argv[i], 0);
    if (!s) {
      std::cout << "ERR " << im.GetErrorString() << '\n';
      continue;
    }
    std::cout << "OK " << s->mNumMeshes << " " << s->mNumMaterials << '\n';
    write(&s->mNumMeshes);
    write(&s->mNumMaterials);
    for (unsigned j = 0; j < s->mNumMeshes; ++j) {
      auto &mesh = *s->mMeshes[j];
      name(mesh.mName);
      write(&mesh.mPrimitiveTypes);
      write(&mesh.mMaterialIndex);
      write(&mesh.mNumVertices);
      write(mesh.mVertices, mesh.mNumVertices);
      const bool colors = mesh.HasVertexColors(0);
      write(&colors);
      if (colors)
        write(mesh.mColors[0], mesh.mNumVertices);
      write(&mesh.mNumFaces);
      for (unsigned k = 0; k < mesh.mNumFaces; ++k) {
        const auto &face = mesh.mFaces[k];
        write(&face.mNumIndices);
        write(face.mIndices, face.mNumIndices);
      }
    }
    for (unsigned j = 0; j < s->mNumMaterials; ++j) {
      const auto &m = *s->mMaterials[j];
      write(&m.mNumProperties);
      for (unsigned k = 0; k < m.mNumProperties; ++k) {
        const auto &p = *m.mProperties[k];
        name(p.mKey);
        write(&p.mIndex);
        write(&p.mSemantic);
        write(&p.mType);
        write(&p.mDataLength);
        write(p.mData, p.mDataLength);
      }
    }
  }
  Assimp::DefaultLogger::kill();
  out.close();
  return out.good() ? 0 : 1;
}
