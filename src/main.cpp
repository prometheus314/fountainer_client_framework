#include <iostream>

#include <fountainer/application.hpp>

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr
            << "Usage: fountainer_client <config.json>\n";

        return 1;
    }

    try
    {
        fountainer::Application app(argv[1]);

        return app.run();
    }
    catch (const std::exception& e)
    {
        std::cerr
            << "Fatal error: "
            << e.what()
            << '\n';

        return 1;
    }
}
