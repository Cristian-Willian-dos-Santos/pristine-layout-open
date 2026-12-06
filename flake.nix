{
  description = "Pristine Layout (livre): o filtro da listagem da raiz no kernel Linux";

  # Sem entradas de proposito: este repositorio nao depende de nada do Pristine proprietario nem do
  # nixpkgs. Quem consome (o pristine-layout-core, por exemplo) importa os dados abaixo.
  outputs = { self }: {
    lib.roothide = {
      # serie do kernel ("maior.menor") -> patch que aplica nela com patch -p1
      patches = {
        "6.18" = ./kernel/roothide/patches/6.18/0001-fs-add-pristine-roothide-root-listing-filter.patch;
      };
      # simbolo de Kconfig que liga o filtro (CONFIG_PRISTINE_ROOTHIDE=y)
      kconfigSymbol = "PRISTINE_ROOTHIDE";
      # parametros de execucao do modulo embutido
      parametersDir = "/sys/module/pristine_roothide/parameters";
    };
  };
}
