// AppThtreadBoost.cpp : Ce fichier contient la fonction 'main'. L'exécution du programme commence et se termine à cet endroit.
//
#define _SILENCE_CXX17_RESULT_OF_DEPRECATION_WARNING
#include "Server.h"
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <queue>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include  <thread>
#include "Include.h"


class ThreadPoolv2 {

private  :
    std::atomic<bool> stop; 
    std::vector <std::thread> workers;
    std::queue <std::function<void()>> tasks; 
    std::mutex mtx; 
    std::condition_variable cv_;
public :
    ThreadPoolv2(size_t numThreads);
    ~ThreadPoolv2();

    template<typename F, typename... Args>
    auto enqueue(F&& f, Args&&... args) -> std::future<typename std::result_of<F(Args...)>::type>;


};
template<typename F, typename... Args>
auto ThreadPoolv2::enqueue(F&& f, Args&&... args) -> std::future<typename std::result_of<F(Args...)>::type> {
    using return_type = typename std::result_of<F(Args...)>::type;

    auto task = std::make_shared<std::packaged_task<return_type()>>(
        std::bind(std::forward<F>(f), std::forward<Args>(args)...)
    );

    std::future<return_type> res = task->get_future();

    {
        std::unique_lock<std::mutex> lock(mtx);
        if (stop) {
            throw std::runtime_error("enqueue on stopped ThreadPool");
        }
        tasks.emplace([task]() { (*task)(); });
    }

    cv_.notify_one();
    return res;
}
// ThreadPool Implementation
ThreadPoolv2::ThreadPoolv2(size_t numThreads) : stop(false) {
    for (size_t i = 0; i < numThreads; ++i) {
        workers.emplace_back([this] {
            while (true) {
                std::function<void()> task;
                {
                    std::unique_lock<std::mutex> lock(this->mtx);
                    this->cv_.wait(lock, [this] {
                        return this->stop || !this->tasks.empty();
                        });

                    if (this->stop && this->tasks.empty()) {
                        return;
                    }

                    task = std::move(this->tasks.front());
                    this->tasks.pop();
                }
                task();
            }
            });
    }
}

ThreadPoolv2::~ThreadPoolv2() {
    stop = true;
    cv_.notify_all();
    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}
int FindPattern(const std::string& str, const  std::string& pat, int pos_start=0, int first=1)
{

    int  pos= -1;
    pos = str.find(pat, pos_start);
    if (pos != std::string::npos) return pos;
    return pos;
}

void replaceAllSubstr(std::string& str, const std::string from, const std::string& to)
{

    if (from.empty())return;
    size_t  pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.length(), to);
        pos += to.length();
    }

}
int main()
{
    std::string username;
    ThreadPoolv2 pool(2);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
   auto fut = pool.enqueue([] {
        mainserver();
        });
  
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    fut.get();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::cout << "eter paragraphe" << std::endl;
    std::cin >> username;
    std::string pat = "ayoub";
    int p = 0;
    p = FindPattern(username, pat, 0, 2);
    std::cout << p << std::endl;
}

// Exécuter le programme : Ctrl+F5 ou menu Déboguer > Exécuter sans débogage
// Déboguer le programme : F5 ou menu Déboguer > Démarrer le débogage

// Astuces pour bien démarrer : 
//   1. Utilisez la fenêtre Explorateur de solutions pour ajouter des fichiers et les gérer.
//   2. Utilisez la fenêtre Team Explorer pour vous connecter au contrôle de code source.
//   3. Utilisez la fenêtre Sortie pour voir la sortie de la génération et d'autres messages.
//   4. Utilisez la fenêtre Liste d'erreurs pour voir les erreurs.
//   5. Accédez à Projet > Ajouter un nouvel élément pour créer des fichiers de code, ou à Projet > Ajouter un élément existant pour ajouter des fichiers de code existants au projet.
//   6. Pour rouvrir ce projet plus tard, accédez à Fichier > Ouvrir > Projet et sélectionnez le fichier .sln.
